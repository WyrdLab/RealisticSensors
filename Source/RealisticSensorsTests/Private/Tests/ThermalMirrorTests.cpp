// ThermalMirrorTests.cpp — a smooth surface mirrors what stands around it (FThermalConfig::bMirrorNeighbours).
//
//   .Joining — a wall of 324 pieces with doors and windows becomes a few boxes that cover it and nothing else; two houses
//     with an alley between them stay two; a hot piece in a cold wall stays a box of its own, and the mirror still meets it;
//     the order the pieces come in changes nothing. Of too many boxes the largest seen from the camera are listed, one in
//     the list keeps its place against one of nearly its size, the road is no box, and a room round the camera is left out.
//   .Neighbours — the C++ copy of the shader's search: the nearest box is met; a box of the pixel's own row never; a box
//     without a row not by a pixel that stands in it; another object's box at once by a pixel that stands in it; a warm spot
//     only behind the side of its own box; a rough surface softens an edge.
//   .Packing — a full list of turned boxes with all their spots goes into its lines and comes back: every box is met on each
//     of its sides with that side's radiance. Surroundings moved onto a wider scale keep their radiances, and the scale
//     stops where the cold sky would come in steps.
//   .ShaderNumbers — the positions and sizes the shader names again are the C++ ones.
// What the shader itself draws needs a GPU, and no test here has one.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.Mirror; Quit"

#include "Misc/AutomationTest.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Thermal/ThermalMirror.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace RsMirrorTest
{
    using namespace RS::Thermal;
    using namespace RS::Thermal::Mirror;

    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FBoxShape Box(const FVector& Centre, const FVector& Size, const double Yaw_deg = 0.0)
    {
        return { Centre, FQuat(FVector::UpVector, FMath::DegreesToRadians(Yaw_deg)), Size * 0.5 };
    }

    void Add(TArray<FPiece>& To, const FBoxShape& Shape, const float T_C)
    {
        FPiece Piece;
        Piece.Shape = Shape;
        Piece.Id = 1 + To.Num();
        Piece.Row = 1 + To.Num();
        Piece.Looks = { T_C, T_C };
        To.Add(Piece);
    }

    /** A wall along X, 36 m by 10 m, of plates of 1 m, with three doors and a row of windows in three storeys; turned as a whole. */
    TArray<FPiece> Wall(const double Yaw_deg, const TFunctionRef<float(int32 X, int32 Z)> T_C)
    {
        TArray<FPiece> Out;
        const FQuat Turn(FVector::UpVector, FMath::DegreesToRadians(Yaw_deg));
        for (int32 z = 0; z < 10; ++z)
        {
            for (int32 x = 0; x < 36; ++x)
            {
                const bool bDoor = z < 2 && x % 12 == 6, bWindow = (z == 4 || z == 7 || z == 8) && x % 4 == 1;
                if (bDoor || bWindow) { continue; }
                Add(Out, Box(Turn.RotateVector(FVector(100.0 * x + 50.0, z % 2 == 0 ? 0.0 : 3.0, 100.0 * z + 50.0)), FVector(100.0, 20.0, 100.0), Yaw_deg), T_C(x, z));
            }
        }
        return Out;
    }

    /** A box whose sides all send one radiance. */
    FListed Listed(const FBoxShape& Shape, const int32 Row, const float Radiance)
    {
        FListed Out;
        Out.Shape = Shape;
        Out.Row = Row;
        for (float& Side : Out.Radiance) { Side = Radiance; }
        return Out;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorJoiningTest, "RealisticSensors.Thermal.Mirror.Joining", RsMirrorTest::TestFlags)
bool FRSThermalMirrorJoiningTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorTest;
    {
        TArray<FPiece> Pieces = Wall(30.0, [](const int32 X, const int32 Z) { return 12.0f + 0.5f * ((X + Z) % 3); });
        TestTrue(TEXT("precondition: a wall of 300 pieces or more"), Pieces.Num() >= 300);
        const TArray<FJoined> Boxes = Join(Pieces);
        TestTrue(*FString::Printf(TEXT("a wall of %d pieces becomes 12 boxes or fewer (%d)"), Pieces.Num(), Boxes.Num()), Boxes.Num() <= 12);
        int32 Held = 0;
        double Area = 0.0;
        for (const FJoined& B : Boxes)
        {
            Held += B.Pieces.Num();
            Area += 4.0 * B.Shape.Half.X * B.Shape.Half.Z;
            TestTrue(TEXT("and is as thin as the wall"), B.Shape.Half.Y <= 15.0);
            TestTrue(TEXT("a joined box has no row"), B.Pieces.Num() == 1 || B.Row == 0);
        }
        TestEqual(TEXT("every piece is in one box"), Held, Pieces.Num());
        TestTrue(*FString::Printf(TEXT("the boxes cover the wall and no more: %.0f of 360 square metres"), Area / 1.0e4), Area > 0.8 * 360.0e4 && Area < 1.02 * 360.0e4);

        TArray<FPiece> Backward;
        for (int32 i = Pieces.Num() - 1; i >= 0; --i) { Backward.Add(Pieces[i]); }
        const TArray<FJoined> Again = Join(Backward);
        bool bSame = Again.Num() == Boxes.Num();
        for (int32 i = 0; bSame && i < Boxes.Num(); ++i)
        {
            bSame = Again[i].Id == Boxes[i].Id && FVector::Dist(Again[i].Shape.Centre, Boxes[i].Shape.Centre) < 0.01;
        }
        TestTrue(TEXT("the order of the pieces changes nothing"), bSame);
    }
    {
        TArray<FPiece> Pieces = Wall(0.0, [](int32, int32) { return 12.0f; });
        for (int32 x = 0; x < 36; ++x) { Add(Pieces, Box(FVector(100.0 * x + 50.0, -15.0, 1015.0), FVector(100.0, 50.0, 30.0)), 12.0f); }
        const TArray<FJoined> Boxes = Join(Pieces);
        TestEqual(TEXT("a wall with a cornice is one box"), Boxes.Num(), 1);
        TestTrue(TEXT("whose side is the wall's, not the cornice's"), Boxes[0].Shape.Centre.Y - Boxes[0].Shape.Half.Y > -10.5);
        TestTrue(TEXT("and whose top is the cornice's"), Boxes[0].Shape.Centre.Z + Boxes[0].Shape.Half.Z > 1029.0);
    }
    {
        TArray<FPiece> Houses;
        for (int32 House = 0; House < 2; ++House)
        {
            for (int32 i = 0; i < 4; ++i) { Add(Houses, Box(FVector(1200.0 * House + 250.0 * i + 125.0, 0.0, 300.0), FVector(250.0, 800.0, 600.0)), 12.0f); }
        }
        TestEqual(TEXT("two houses with an alley of 2 m stay two"), Join(Houses).Num(), 2);
    }
    {
        // One plate of 40 C in the wall of 12 C.
        const TArray<FPiece> Pieces = Wall(0.0, [](const int32 X, const int32 Z) { return X == 15 && Z == 3 ? 40.0f : 12.0f; });
        const TArray<FJoined> Boxes = Join(Pieces);
        TArray<FListed> List;
        bool bOwn = false;
        for (const FJoined& B : Boxes)
        {
            const bool bHot = Pieces[B.Pieces[0]].Looks.Shade_C > 30.0f;
            bOwn |= bHot && B.Pieces.Num() == 1;
            List.Add(Listed(B.Shape, B.Row, bHot ? 1.0f : 0.25f));
        }
        TestTrue(TEXT("a hot piece in a cold wall stays its own"), bOwn);
        TestTrue(*FString::Printf(TEXT("and the wall round it still fits the list (%d boxes)"), List.Num()), List.Num() <= 20);
        const TArray<Branch::FLine> Lines = PackBoxes(List, FVector::ZeroVector, 0.0f, 1.0f);
        TestEqual(TEXT("the mirror meets it"), Neighbours(Lines, FVector(1550.0, -900.0, 350.0), FVector::RightVector, 0, 0.0f, 0.0f), 1.0f, 1.0e-4f);
        TestEqual(TEXT("and the wall beside it"), Neighbours(Lines, FVector(1850.0, -900.0, 350.0), FVector::RightVector, 0, 0.0f, 0.0f), 0.25f, 1.0e-4f);
    }
    {
        // A row of 80 posts, a road, and a room round the camera.
        TArray<FJoined> Boxes;
        auto Thing = [&Boxes](const FBoxShape& Shape) { Boxes.AddDefaulted_GetRef().Shape = Shape; Boxes.Last().Id = Boxes.Num(); };
        const FVector Camera(0.0, 0.0, 150.0);
        for (int32 i = 0; i < 80; ++i) { Thing(Box(FVector(1000.0 + 100.0 * i, 0.0, 100.0), FVector(50.0, 50.0, 200.0))); }
        Thing(Box(FVector(5000.0, 0.0, -5.0), FVector(10000.0, 800.0, 10.0)));
        Thing(Box(FVector(0.0, 0.0, 200.0), FVector(800.0, 800.0, 400.0)));
        FChoice Choice = Choose(Boxes, Camera, TSet<uint64>());
        TestEqual(TEXT("the list is full"), Choice.Taken.Num(), MaxBoxes);
        TestEqual(TEXT("the others are counted, the road is not"), Choice.NumTooMany, 80 - MaxBoxes);
        TestEqual(TEXT("the room is left out and counted"), Choice.NumAround, 1);
        TestFalse(TEXT("the farthest go first"), Choice.Taken.Contains(MaxBoxes));
        TSet<uint64> Held;
        Held.Add(Boxes[MaxBoxes].Id);
        Choice = Choose(Boxes, Camera, Held);
        TestTrue(TEXT("one that holds a place keeps it"), Choice.Taken.Contains(MaxBoxes) && !Choice.Taken.Contains(MaxBoxes - 1));
        Held.Add(Boxes[79].Id);
        TestFalse(TEXT("but not against those that are clearly larger"), Choose(Boxes, Camera, Held).Taken.Contains(79));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorNeighboursTest, "RealisticSensors.Thermal.Mirror.Neighbours", RsMirrorTest::TestFlags)
bool FRSThermalMirrorNeighboursTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorTest;
    constexpr float Sky = 0.0f, Exact = 1.0e-4f;
    const FVector North = FVector::ForwardVector;
    const FVector Up = FVector(1.0, 0.0, 0.5).GetSafeNormal();

    // Two boxes one behind the other, the far one taller, seen from the south.
    const TArray<FListed> Two = { Listed(Box(FVector(1000.0, 0.0, 100.0), FVector(200.0)), 7, 0.5f),
                                  Listed(Box(FVector(2000.0, 0.0, 300.0), FVector(200.0, 200.0, 600.0)), 8, 0.75f) };
    TArray<Branch::FLine> Lines = PackBoxes(Two, FVector(-300.0, 20.0, 5.0), 0.0f, 1.0f);
    auto Look = [&Lines](const FVector& At, const FVector& Toward, const int32 Row = 0, const float Roughness = 0.0f)
    {
        return Neighbours(Lines, At, Toward, Row, Roughness, Sky);
    };
    TestEqual(TEXT("the nearest box is met"), Look(FVector(0.0, 0.0, 50.0), North), 0.5f, Exact);
    TestEqual(TEXT("the far one over it"), Look(FVector(0.0, 0.0, 250.0), North), 0.75f, Exact);
    TestEqual(TEXT("past both the sky"), Look(FVector(0.0, 0.0, 250.0), Up), Sky, Exact);
    TestEqual(TEXT("and behind the pixel nothing"), Look(FVector(0.0, 0.0, 50.0), -North), Sky, Exact);
    TestEqual(TEXT("a pixel never meets its own row"), Look(FVector(0.0, 0.0, 50.0), North, 7), 0.75f, Exact);
    TestEqual(TEXT("another object's box is met at once by a pixel that stands in it"), Look(FVector(1000.0, 0.0, 5.0), Up), 0.5f, Exact);

    // The same two without rows: a pixel that stands in one, or on its surface, looks past it.
    TArray<FListed> NoRows = Two;
    for (FListed& B : NoRows) { B.Row = 0; }
    Lines = PackBoxes(NoRows, FVector::ZeroVector, 0.0f, 1.0f);
    TestEqual(TEXT("a box without a row is not met from inside"), Look(FVector(1000.0, 0.0, 50.0), North, 3), 0.75f, Exact);
    TestEqual(TEXT("nor from its own surface"), Look(FVector(1000.0, 0.0, 200.5), FVector(0.1, 0.0, -1.0).GetSafeNormal(), 3), Sky, Exact);

    // An edge, from 10 m off: half the way in over the width it is softened by, a rough surface sees half of each.
    const float Width = SpreadPerCm * 0.2f * 0.2f * 900.0f;
    Lines = PackBoxes({ Two[0] }, FVector::ZeroVector, 0.0f, 1.0f);
    TestEqual(TEXT("a smooth surface sees a sharp edge"), Look(FVector(0.0, 0.0, 200.0 - 0.5 * Width), North), 0.5f, Exact);
    TestEqual(TEXT("a rougher one a soft edge"), Look(FVector(0.0, 0.0, 200.0 - 0.5 * Width), North, 0, 0.2f), 0.25f, 1.0e-3f);
    TestEqual(TEXT("and the box itself further in"), Look(FVector(0.0, 0.0, 200.0 - 1.1 * Width), North, 0, 0.2f), 0.5f, 1.0e-3f);

    // A warm spot on the south side: seen there, not from the north, and not past its box though it stands out of it.
    TArray<FListed> Warm = { Two[0] };
    Warm[0].Spots.Add({ FVector(-1.0, 0.0, 0.9), FVector(0.1, 0.5, 0.3), 1.0f });
    Lines = PackBoxes(Warm, FVector::ZeroVector, 0.0f, 1.0f);
    TestEqual(TEXT("a warm spot is seen on its box"), Look(FVector(0.0, 0.0, 190.0), North), 1.0f, Exact);
    TestEqual(TEXT("beside it the side"), Look(FVector(0.0, 80.0, 190.0), North), 0.5f, Exact);
    TestEqual(TEXT("not from the other side"), Look(FVector(2000.0, 0.0, 190.0), -North), 0.5f, Exact);
    TestEqual(TEXT("and only where its box is met"), Look(FVector(0.0, 0.0, 210.0), North), Sky, Exact);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorPackingTest, "RealisticSensors.Thermal.Mirror.Packing", RsMirrorTest::TestFlags)
bool FRSThermalMirrorPackingTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorTest;
    // A field of 64 turned boxes far from the world's middle, eight spots on each.
    const FVector Middle(250000.0, -130000.0, 900.0);
    constexpr float Cold = 3.0f, Warm = 7.0f;
    TArray<FListed> List;
    for (int32 i = 0; i < MaxBoxes; ++i)
    {
        FListed B = Listed(Box(Middle + FVector(2000.0 * (i % 8), 2000.0 * (i / 8), 100.0 * (i % 5)), FVector(300.0, 200.0, 400.0), 7.0 * i), 100 + i, 0.0f);
        for (int32 k = 0; k < NumSides; ++k) { B.Radiance[k] = Cold + (Warm - Cold) * (6 * i + k) / (6.0f * MaxBoxes); }
        for (int32 s = 0; s < MaxSpots; ++s) { B.Spots.Add({ FVector(-1.0, -0.8 + 0.2 * s, 0.9), FVector(0.05, 0.08, 0.05), Warm }); }
        List.Add(B);
    }
    const TArray<Branch::FLine> Lines = PackBoxes(List, Middle + FVector(33.3, 7.7, 1.1), Cold, Warm);
    TestEqual(TEXT("a full list takes the lines kept for it"), Lines.Num(), Branch::MirrorLines);
    float Largest = 0.0f;
    bool bSpots = true;
    for (int32 i = 0; i < List.Num(); ++i)
    {
        for (int32 k = 0; k < NumSides; ++k)
        {
            const FVector Out = SideNormal(List[i].Shape, k), From = List[i].Shape.Centre + Out * (List[i].Shape.Half[k / 2] + 50.0);
            const float Place = Neighbours(Lines, From, -Out, 0, 0.0f, -1.0f);
            Largest = FMath::Max(Largest, FMath::Abs(Cold + Place * (Warm - Cold) - List[i].Radiance[k]));
        }
        const FVector Spot = List[i].Shape.Centre + List[i].Shape.Turn.RotateVector(FVector(-1.0, -0.4, 0.9) * List[i].Shape.Half);
        const FVector Out = SideNormal(List[i].Shape, 0);
        bSpots &= FMath::Abs(Neighbours(Lines, Spot + Out * 50.0, -Out, 0, 0.0f, 0.0f) - 1.0f) < 1.0e-4f;
    }
    TestTrue(*FString::Printf(TEXT("every side comes back with its radiance (%.6f off)"), Largest), Largest < 1.0e-4f);
    TestTrue(TEXT("and every box with its spots"), bSpots);
    TestEqual(TEXT("an empty list is one line that names no group"), PackBoxes({}, Middle, Cold, Warm)[0].V[0], 0.0f);

    Branch::FShineValues Shine;
    Shine.ReflectedCold = Cold;
    Shine.ReflectedWarm = Warm;
    Shine.Ground = 0.75f;
    Shine.SkyByDirection[90] = 0.25f;
    Rescale(Shine, 2.0f, 12.0f);
    TestEqual(TEXT("on a wider scale the ground keeps its radiance"), 2.0f + 10.0f * Shine.Ground, 6.0f, 1.0e-5f);
    TestEqual(TEXT("and so does the sky"), 2.0f + 10.0f * Shine.SkyByDirection[90], 4.0f, 1.0e-5f);

    // Rounding to half of one of the 1024 steps moves a mirror that reads as the air by 0.05 C at most.
    TestEqual(TEXT("something a little warmer is taken in whole"), WarmEnd(1.0f, 2.0f, 2.5f, 0.02f), 2.5f);
    TestEqual(TEXT("something hot only up to there"), WarmEnd(1.0f, 2.0f, 50.0f, 0.02f), 1.0f + 0.02f * 0.05f * 2048.0f, 1.0e-5f);
    TestEqual(TEXT("and the scale is never cut below what it was"), WarmEnd(1.0f, 9.0f, 50.0f, 0.02f), 9.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorShaderNumbersTest, "RealisticSensors.Thermal.Mirror.ShaderNumbers", RsMirrorTest::TestFlags)
bool FRSThermalMirrorShaderNumbersTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorTest;
    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("RealisticSensors"));
    FString Shader;
    if (!TestTrue(TEXT("ThermalSide.ush was read"), Plugin.IsValid()
            && FFileHelper::LoadFileToString(Shader, *(Plugin->GetBaseDir() / TEXT("Shaders/Private/ThermalSide.ush")))))
    {
        return false;
    }
    const TArray<FString> Wants = {
        FString::Printf(TEXT("static const int MirrorBoxTexels = %d;"), BoxTexels),
        FString::Printf(TEXT("static const int MirrorSpotTexels = %d;"), SpotTexels),
        FString::Printf(TEXT("static const int MirrorBoxesPerLine = %d;"), BoxesPerLine),
        FString::Printf(TEXT("static const int MirrorSpotsPerLine = %d;"), SpotsPerLine),
        FString::Printf(TEXT("static const int MirrorGroupTexel = %d;"), GroupTexel),
        FString::Printf(TEXT("static const int MirrorMaxGroups = %d;"), MaxBoxes / GroupSize),
        FString::Printf(TEXT("static const int MirrorGroupSize = %d;"), GroupSize),
        FString::Printf(TEXT("static const int MirrorMaxSpots = %d;"), MaxSpots),
        FString::Printf(TEXT("static const int MirrorFirstBoxLine = %d;"), FirstBoxLine),
        FString::Printf(TEXT("static const int MirrorFirstSpotLine = %d;"), FirstSpotLine),
        FString::Printf(TEXT("static const float MirrorSpreadPerCm = %.8f;"), SpreadPerCm),
        FString::Printf(TEXT("static const float MirrorSpotReachCm = %.1f;"), SpotReach_cm),
        FString::Printf(TEXT("static const float MirrorStandingCm = %.1f;"), StandingMargin_cm),
    };
    for (const FString& Want : Wants)
    {
        TestTrue(*FString::Printf(TEXT("the shader says '%s'"), *Want), Shader.Contains(Want, ESearchCase::CaseSensitive));
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
