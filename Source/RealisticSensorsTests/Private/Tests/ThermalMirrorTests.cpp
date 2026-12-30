// ThermalMirrorTests.cpp — a smooth surface mirrors what stands around it (FThermalConfig::bMirrorNeighbours).
//
//   .Joining — a wall of 324 pieces with doors and windows becomes a few boxes that cover it and nothing else; two houses
//     with an alley between them stay two; a piece 12 C warmer in a cold wall stays a box of its own, and the mirror still meets
//     it, one 8 C warmer vanishes; the order the pieces come in changes nothing. Of too many boxes those that show most from the
//     camera are listed, whatever order they are offered in; a room round the camera is left out.
//   .Fading — on four drives past 240 cars and walls no box of the list comes or goes at once, though many do come and go, nor when
//     the camera passes a car closely; the order they are offered in changes no bit; while there is room for all of them each is
//     there in full. What stands in a yard is
//     in the list before the houses its walls hide; with more houses than are looked at nothing comes at once either,
//     nor what stands behind a box that comes to be looked at.
//   .Sides — what a side sends: warmer in the sun than turned away from it or in shade, and the more of the surroundings the
//     less it is a black body.
//   .Neighbours — the C++ copy of the shader's search: the nearest box is met, the second behind it where the first is not
//     solid; a pixel does not meet the box of its own object, or one without a row, that it stands in; another object's box at
//     once by a pixel that stands in it; of two at one place the smaller; a warm spot only behind the side of its own box; a
//     rough surface softens an edge, the more the farther off, a floor more upward than to the sides, and none where a wall goes on
//     in the next box.
//   .Packing — a full list of turned boxes with all their spots goes into its lines and comes back: every box is met on each
//     of its sides with that side's radiance. Surroundings moved onto a wider scale keep their radiances; the scale bends for a
//     hot thing where the cold sky would come in steps, and stops where the hot thing would.
//   .World — a small world: a thing hidden, moved, added or taken away is hidden, moved, there or gone in the next list, and only
//     its own piece of ground is joined again; a second sensor joins nothing again; the order the world lists its things in
//     changes no number. In a wall of plates a warm door and a cold window are seen at their own temperatures, the wall between them
//     at its own; a vent, too small to be seen, and a plate behind the wall are not. Many vents warm their wall as much beside a door
//     of their material as without one. A warm spot for one material warms that one's part of the side.
//   .Changes — what did not fit a mirror when it was first seen, a thing of no size or an instance in a pool, is there once it does.
//     A canopy that was the ground while no landscape lay under it is a canopy once one does, and the other way round.
//   .FrameScale — a frame's copy is decoded on the scale its list was packed on, the bend for a hot thing included.
//   .HotThing — a road that mirrors a thing of 150 C reads what the balance of the radiances gives, and a mirror of the air in the
//     same picture still reads the air.
//   .ShaderNumbers — the positions and sizes the shader names again are the C++ ones.
// What the shader itself draws needs a GPU, and no test here has one.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.Mirror; Quit"

#include "Algo/Reverse.h"
#include "Misc/AutomationTest.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "CameraSensors/Segmentation/Thermal/ThermalNeighbourList.h"
#include "CameraSensors/Segmentation/Thermal/ThermalTerrain.h"
#include "Components/InstancedSkinnedMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Landscape.h"
#include "LandscapeDataAccess.h"
#include "../TestJudgesOwnLogLines.h"
#include "../TestPolledSensors.h"
#include "../TestSwitchedMaterial.h"
#include "../TestThermalFrames.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/ThermalMirror.h"
#include "Thermal/ThermalPixelDecode.h"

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
        // A front of 15 x 12 m with windows, a door and a cornice. On the way a box takes in a column of tiles that sticks out of it.
        TArray<FPiece> Front;
        for (int32 x = 0; x < 15; ++x)
        {
            for (int32 z = 0; z < 12; ++z)
            {
                const int32 Floor = z / 4, Row = z % 4;
                if (Floor == 0 && Row < 3 && (x == 6 || x == 7)) { continue; }
                if (x % 3 == 1 && (Row == 1 || Row == 2))
                {
                    if (Row == 1) { Add(Front, Box(FVector(100.0 * x + 50.0, -2.5, 100.0 * z + 100.0), FVector(100.0, 5.0, 200.0)), 9.5f); }
                    continue;
                }
                Add(Front, Box(FVector(100.0 * x + 50.0, 0.0, 100.0 * z + 50.0), FVector(100.0, 30.0, 100.0)), 14.0f + 0.4f * Floor);
            }
            Add(Front, Box(FVector(100.0 * x + 50.0, -12.5, 1215.0), FVector(100.0, 55.0, 30.0)), 13.0f);
        }
        const TArray<FJoined> Boxes = Join(Front);
        double From = MAX_dbl, To = -MAX_dbl;
        for (const FJoined& B : Boxes) { From = FMath::Min(From, B.Shape.Centre.X - B.Shape.Half.X); To = FMath::Max(To, B.Shape.Centre.X + B.Shape.Half.X); }
        TestTrue(*FString::Printf(TEXT("a front of 15 m reaches from its first tile to its last: %.0f to %.0f cm"), From, To), FMath::Abs(From) < 1.0 && FMath::Abs(To - 1500.0) < 1.0);
    }
    {
        // A road 2 cm thick beside a pavement of 30 cm.
        TArray<FPiece> Ground;
        Add(Ground, Box(FVector(0.0, 0.0, 0.0), FVector(6000.0, 700.0, 2.0)), 12.0f);
        Add(Ground, Box(FVector(0.0, 475.0, 0.0), FVector(6000.0, 250.0, 30.0)), 12.0f);
        const TArray<FJoined> Boxes = Join(Ground);
        TestEqual(TEXT("a road and its pavement, as warm as each other, are one box"), Boxes.Num(), 1);
        TestTrue(TEXT("as wide as both"), FMath::IsNearlyEqual(Boxes[0].Shape.Half.Y, 475.0, 1.0) && FMath::IsNearlyEqual(Boxes[0].Shape.Centre.Y, 125.0, 1.0));
    }
    {
        TArray<FPiece> Houses;
        for (int32 House = 0; House < 2; ++House)
        {
            for (int32 i = 0; i < 4; ++i) { Add(Houses, Box(FVector(1200.0 * House + 250.0 * i + 125.0, 0.0, 300.0), FVector(250.0, 800.0, 600.0)), 12.0f); }
        }
        TestEqual(TEXT("two houses with an alley of 2 m stay two"), Join(Houses).Num(), 2);
    }
    for (const float Warmer : { 8.0f, 12.0f })
    {
        // One warmer plate in the wall of 12 C: past the limit it is seen for itself, below it vanishes in the wall.
        const TArray<FPiece> Pieces = Wall(0.0, [Warmer](const int32 X, const int32 Z) { return X == 15 && Z == 3 ? 12.0f + Warmer : 12.0f; });
        const TArray<FJoined> Boxes = Join(Pieces);
        TArray<FListed> List;
        bool bOwn = false;
        for (const FJoined& B : Boxes)
        {
            const bool bHot = Pieces[B.Pieces[0]].Looks.Shade_C > 13.0f && B.Pieces.Num() == 1;
            bOwn |= bHot;
            List.Add(Listed(B.Shape, 0, bHot ? 1.0f : 0.25f));
        }
        TestEqual(*FString::Printf(TEXT("a plate %.0f C warmer than its wall is its own: past 10 C"), Warmer), bOwn, Warmer > 10.0f);
        TestTrue(*FString::Printf(TEXT("and the wall round it still fits the list (%d boxes)"), List.Num()), List.Num() <= 20);
        const TArray<Branch::FLine> Lines = PackBoxes(List, FVector::ZeroVector, 0.0f, 1.0f);
        TestEqual(TEXT("the mirror shows it, or the wall"), Neighbours(Lines, FVector(1550.0, -900.0, 350.0), FVector::RightVector, FVector::RightVector, 0, 0.0f, 0.0f), bOwn ? 1.0f : 0.25f, 1.0e-4f);
        TestEqual(TEXT("and the wall beside it"), Neighbours(Lines, FVector(1850.0, -900.0, 350.0), FVector::RightVector, FVector::RightVector, 0, 0.0f, 0.0f), 0.25f, 1.0e-4f);
    }
    {
        // Posts all round the camera, each farther than the last, none before another; and a room round the camera.
        const FVector Camera(0.0, 0.0, 150.0);
        auto Post = [](const int32 i) { const double Turn = UE_DOUBLE_TWO_PI * i / 80.0; return Box(FVector((2000.0 + 20.0 * i) * FMath::Cos(Turn), (2000.0 + 20.0 * i) * FMath::Sin(Turn), 100.0), FVector(50.0, 50.0, 200.0)); };
        auto Chosen = [&](const bool bBackward, int32& OutAround, int32& OutTooMany)
        {
            FChooser Chooser(Camera);
            for (int32 k = 0; k < 80; ++k)
            {
                const int32 i = bBackward ? 79 - k : k;
                Chooser.Offer(Post(i), FVector3f::OneVector, 100 + i, i);
            }
            Chooser.Offer(Box(FVector(0.0, 0.0, 200.0), FVector(800.0, 800.0, 400.0)), FVector3f::OneVector, 99, 80);
            TArray<int64> Out;
            for (const FChooser::FTaken& One : Chooser.Take()) { Out.Add(One.Tag); }
            OutAround = Chooser.NumAround;
            OutTooMany = Chooser.NumTooMany;
            return Out;
        };
        int32 Around = 0, TooMany = 0;
        const TArray<int64> First = Chosen(false, Around, TooMany);
        TestEqual(TEXT("the list is full"), First.Num(), MaxBoxes);
        TestEqual(TEXT("the others are counted"), TooMany, 80 - MaxBoxes);
        TestEqual(TEXT("the room is left out and counted"), Around, 1);
        TestTrue(TEXT("the farthest go first"), First.Contains(0) && !First.Contains(79));
        TestTrue(TEXT("offered backward, the same are taken"), Chosen(true, Around, TooMany) == First);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorFadingTest, "RealisticSensors.Thermal.Mirror.Fading", RsMirrorTest::TestFlags)
bool FRSThermalMirrorFadingTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorTest;
    // A street along X: on either side a row of cars, people behind them, and walls behind those.
    FRandomStream Random(7);
    TArray<FBoxShape> Street;
    for (int32 i = 0; i < 40; ++i)
    {
        const double X = 350.0 * i - 3000.0;
        for (const double Side : { -1.0, 1.0 })
        {
            Street.Add(Box(FVector(X + Random.FRandRange(-60.0, 60.0), Side * 520.0, 60.0), FVector(Random.FRandRange(200.0, 440.0), 180.0, Random.FRandRange(70.0, 150.0)), Random.FRandRange(-3.0, 3.0)));
            Street.Add(Box(FVector(X + Random.FRandRange(-150.0, 150.0), Side * Random.FRandRange(750.0, 1000.0), 80.0), FVector(50.0, 50.0, Random.FRandRange(100.0, 180.0)), Random.FRandRange(0.0, 90.0)));
            Street.Add(Box(FVector(X, Side * 1200.0, 300.0), FVector(300.0, Random.FRandRange(60.0, 200.0), Random.FRandRange(400.0, 1200.0))));
        }
    }
    using FBoxes = TConstArrayView<FBoxShape>;
    auto Taken = [](const FBoxes Boxes, const FVector& Camera, const bool bBackward)
    {
        FChooser Chooser(Camera);
        for (int32 k = 0; k < Boxes.Num(); ++k)
        {
            const int32 i = bBackward ? Boxes.Num() - 1 - k : k;
            Chooser.Offer(Boxes[i], FVector3f::OneVector, 1 + i, i);
        }
        return Chooser.Take();
    };
    struct FDrive
    {
        float Largest = 0.0f;   // the most a box's share changes from one pose to the next
        int32 NumEntered = 0, NumLeft = 0;
        bool bSameBackward = true;
    };
    auto Drive = [&Taken](const FBoxes Boxes, const FVector& From, const FVector& Step, const int32 Poses)
    {
        FDrive Out;
        TArray<float> Was, Is;
        for (int32 n = 0; n < Poses; ++n)
        {
            const TArray<FChooser::FTaken> List = Taken(Boxes, From + Step * n, false);
            Is.Init(0.0f, Boxes.Num());
            for (const FChooser::FTaken& One : List) { Is[One.Tag] = One.Share; }
            const TArray<FChooser::FTaken> Backward = n % 10 == 0 ? Taken(Boxes, From + Step * n, true) : List;
            Out.bSameBackward &= List.Num() == Backward.Num();
            for (int32 i = 0; Out.bSameBackward && i < List.Num(); ++i) { Out.bSameBackward = List[i].Tag == Backward[i].Tag && List[i].Share == Backward[i].Share; }
            for (int32 i = 0; n > 0 && i < Boxes.Num(); ++i)
            {
                Out.Largest = FMath::Max(Out.Largest, FMath::Abs(Is[i] - Was[i]));
                Out.NumEntered += Was[i] == 0.0f && Is[i] > 0.0f;
                Out.NumLeft += Was[i] > 0.0f && Is[i] == 0.0f;
            }
            Was = Is;
        }
        return Out;
    };

    // Along the middle, low, beside the cars, and rising past their roofs; 4 m each. In steps of a few millimetres what only changes fast
    // changes little, and what jumps still jumps.
    const TPair<FVector, FVector> Drives[] = { { FVector(0.0, 30.0, 160.0), FVector(0.25, 0.0, 0.0) }, { FVector(0.0, 30.0, 90.0), FVector(0.25, 0.0, 0.0) },
                                               { FVector(0.0, 300.0, 120.0), FVector(0.25, 0.0, 0.0) }, { FVector(0.0, 30.0, 40.0), FVector(0.0, 0.0, 0.25) } };
    for (const TPair<FVector, FVector>& One : Drives)
    {
        const FDrive Is = Drive(Street, One.Key, One.Value, 1600);
        const FString Where = One.Key.ToCompactString();
        TestTrue(*FString::Printf(TEXT("precondition: from %s boxes come into the list and leave it (%d and %d)"), *Where, Is.NumEntered, Is.NumLeft), Is.NumEntered >= 3 && Is.NumLeft >= 3);
        TestTrue(*FString::Printf(TEXT("none of them at once: from one pose to the next the most is %.3f"), Is.Largest), Is.Largest <= 0.1f);
        TestTrue(TEXT("the order they are offered in changes nothing"), Is.bSameBackward);
    }

    const FDrive Close = Drive(Street, FVector(255.0, 420.0, 60.0), FVector(0.02, 0.0, 0.0), 800);
    TestTrue(*FString::Printf(TEXT("nor when the camera leaves a car 7 cm beside it behind: the most is %.3f"), Close.Largest), Close.Largest <= 0.1f);

    const TArray<FChooser::FTaken> Few = Taken(FBoxes(Street).Left(MaxBoxes), FVector(0.0, 30.0, 160.0), false);
    bool bFull = Few.Num() == MaxBoxes;
    for (const FChooser::FTaken& One : Few) { bFull &= One.Share == 1.0f; }
    TestTrue(TEXT("while none is left out each is there in full"), bFull);

    // A yard of 24 m with walls of 4 m and 24 bins in it, and more houses round it than are looked at closely: the houses fill more, but the
    // walls hide them.
    TArray<FBoxShape> Yard;
    for (int32 i = 0; i < 24; ++i) { Yard.Add(Box(FVector(350.0 * (i % 6) - 950.0 + 5.0 * i, 500.0 * (i / 6) - 750.0, 30.0), FVector(50.0, 50.0, 60.0))); }
    for (const double Side : { -1.0, 1.0 })
    {
        Yard.Add(Box(FVector(Side * 1200.0, 0.0, 200.0), FVector(30.0, 2430.0, 400.0)));
        Yard.Add(Box(FVector(0.0, Side * 1200.0, 200.0), FVector(2430.0, 30.0, 400.0)));
    }
    auto House = [&Yard](const int32 X, const int32 Y) { Yard.Add(Box(FVector(1800.0 * X, 1800.0 * Y, 180.0), FVector(1100.0, 1100.0, 360.0))); };
    for (int32 X = -5; X <= 5; ++X) { for (int32 Y = -5; Y <= 5; ++Y) { if (FMath::Abs(X) > 1 || FMath::Abs(Y) > 1) { House(X, Y); } } }
    int32 NumBins = 0;
    for (const FChooser::FTaken& One : Taken(Yard, FVector(0.0, 60.0, 160.0), false)) { NumBins += One.Tag < 24 && One.Share > 0.0f; }
    TestTrue(TEXT("precondition: all of them are looked at"), Yard.Num() <= MaxCandidates);
    TestEqual(TEXT("every bin in the yard is there, though the hidden houses fill more"), NumBins, 24);
    for (int32 X = -9; X <= 9; ++X) { for (int32 Y = -9; Y <= 9; ++Y) { if (FMath::Abs(X) > 5 || FMath::Abs(Y) > 5) { House(X, Y); } } }
    TestTrue(TEXT("precondition: more than are looked at"), Yard.Num() > MaxCandidates);
    const FDrive InYard = Drive(Yard, FVector(-500.0, 60.0, 160.0), FVector(0.25, 0.0, 0.0), 1600);
    TestTrue(*FString::Printf(TEXT("nor does one come at once when it comes to be looked at: the most is %.3f"), InYard.Largest), InYard.Largest <= 0.1f);

    // More posts behind the camera than are looked at closely, and ahead a far wall that shows a third of itself past a near one. A small
    // box stands before that third and comes to be looked at as the camera nears it.
    TArray<FBoxShape> Posts;
    for (int32 i = 0; i < 300; ++i)
    {
        const double Angle = FMath::DegreesToRadians(90.0 + 0.6 * (i + 0.5)), Dist = 2000.0 + 2000.0 * ((113 * i) % 300) / 300.0;
        Posts.Add(Box(FVector(Dist * FMath::Cos(Angle) - 300.0, Dist * FMath::Sin(Angle), 60.0), FVector(10.0, 10.0, 120.0)));
    }
    const int32 FarWall = Posts.Num();
    Posts.Add(Box(FVector(20000.0, 0.0, 160.0), FVector(50.0, 600.0, 600.0)));
    Posts.Add(Box(FVector(3000.0, -986.5, 160.0), FVector(20.0, 2000.0, 1000.0)));
    Posts.Add(Box(FVector(1500.0, 14.625, 160.0), FVector(14.0, 14.0, 14.0)));
    float WallShare = 0.0f;
    for (const FChooser::FTaken& One : Taken(Posts, FVector(0.0, 0.0, 160.0), false)) { if (One.Tag == FarWall) { WallShare = One.Share; } }
    TestTrue(*FString::Printf(TEXT("precondition: the far wall is there in part (%.2f)"), WallShare), WallShare > 0.1f && WallShare < 0.9f);
    const FDrive ToPost = Drive(Posts, FVector(-250.0, 0.0, 160.0), FVector(1.0, 0.0, 0.0), 500);
    TestTrue(*FString::Printf(TEXT("nor does what a box hides that comes to be looked at: the most is %.3f"), ToPost.Largest), ToPost.Largest <= 0.1f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorSidesTest, "RealisticSensors.Thermal.Mirror.Sides", RsMirrorTest::TestFlags)
bool FRSThermalMirrorSidesTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorTest;
    // The positions are SurfaceScalarNames': a value set of 10 C, up to 30 C more where the sun stands straight on it.
    Branch::FLine Values;
    Values.V[0] = 0.8f;
    Values.V[1] = 0.6f;
    Values.V[4] = 10.0f;
    Values.V[5] = 50.0f;
    Values.V[6] = 1.0f;
    const FBoxShape Shape = Box(FVector::ZeroVector, FVector(400.0, 200.0, 300.0));
    FSun Sun;
    Sun.Toward = FVector(1.0, 0.0, 1.0).GetSafeNormal();
    Sun.Visibility = 1.0f;
    const float Toward = SideTemperature_C(Values, SideNormal(Shape, 1), Sun, 1.0f), Away = SideTemperature_C(Values, SideNormal(Shape, 0), Sun, 1.0f);
    TestEqual(TEXT("the side toward the sun is warm by its slant"), Toward, 10.0f + 30.0f * UE_INV_SQRT_2, 1.0e-3f);
    TestEqual(TEXT("the side away from it is not"), Away, 10.0f, 1.0e-3f);
    TestEqual(TEXT("nor the one toward it in shade"), SideTemperature_C(Values, SideNormal(Shape, 1), Sun, 0.0f), 10.0f, 1.0e-3f);

    // Another box toward the sun shades it, and only when it stands that way; one half solid takes half.
    TArray<FListed> Two = { Listed(Shape, 1, 0.0f), Listed(Box(FVector(500.0, 0.0, 300.0), FVector(200.0, 200.0, 400.0)), 2, 0.0f) };
    const FVector Middle(200.0, 0.0, 0.0);
    TestEqual(TEXT("shaded by what stands toward the sun"), SunPast(Two, 0, Middle, Sun.Toward), 0.0f, 1.0e-4f);
    TestEqual(TEXT("not by what stands away from it"), SunPast(Two, 0, Middle, FVector(-1.0, 0.0, 1.0).GetSafeNormal()), 1.0f, 1.0e-4f);
    Two[1].Solid = FVector3f(0.5f);
    TestEqual(TEXT("half by a tree"), SunPast(Two, 0, Middle, Sun.Toward), 0.5f, 1.0e-4f);

    // The rest of a side's radiance comes from around it: at a wall half of the ground, half of the sky.
    Branch::FShineValues Shine;
    Shine.ReflectedCold = 2.0f;
    Shine.ReflectedWarm = 12.0f;
    Shine.Ground = 1.0f;
    for (float& Sky : Shine.SkyByTilt) { Sky = 0.0f; }
    auto RadianceOf = [](const float T_C) { return 0.5f * T_C; };
    const FSurroundings Around{ Shine, RadianceOf };
    TestEqual(TEXT("a wall reflects half ground, half sky"), SideRadiance(Values, 20.0f, SideNormal(Shape, 1), Around), 0.8f * 10.0f + 0.2f * 7.0f, 1.0e-3f);
    TestEqual(TEXT("a roof the sky"), SideRadiance(Values, 20.0f, SideNormal(Shape, 5), Around), 0.8f * 10.0f + 0.2f * 2.0f, 1.0e-3f);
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
        return Neighbours(Lines, At, Toward, Toward, Row, Roughness, Sky);   // a surface that looks straight at it: its lobe is round
    };
    TestEqual(TEXT("the nearest box is met"), Look(FVector(0.0, 0.0, 50.0), North), 0.5f, Exact);
    TestEqual(TEXT("the far one over it"), Look(FVector(0.0, 0.0, 250.0), North), 0.75f, Exact);
    TestEqual(TEXT("past both the sky"), Look(FVector(0.0, 0.0, 250.0), Up), Sky, Exact);
    TestEqual(TEXT("and behind the pixel nothing"), Look(FVector(0.0, 0.0, 50.0), -North), Sky, Exact);
    TestEqual(TEXT("a pixel does not meet the box of its own object it is on"), Look(FVector(900.5, 0.0, 50.0), North, 7), 0.75f, Exact);
    TestEqual(TEXT("but another box of its own object: a bonnet and its windscreen"), Look(FVector(0.0, 0.0, 50.0), North, 7), 0.5f, Exact);
    TestEqual(TEXT("another object's box is met at once by a pixel that stands in it"), Look(FVector(1000.0, 0.0, 5.0), Up), 0.5f, Exact);

    // The nearer one half solid, a tree: half of what lies behind it shows, box or sky.
    TArray<FListed> Tree = Two;
    Tree[0].Solid = FVector3f(0.5f, 1.0f, 1.0f);
    Lines = PackBoxes(Tree, FVector::ZeroVector, 0.0f, 1.0f);
    TestEqual(TEXT("through a tree the box behind it"), Look(FVector(0.0, 0.0, 50.0), North), 0.5f * 0.5f + 0.5f * 0.75f, Exact);
    TestEqual(TEXT("and from the other side the tree behind the box is hidden"), Look(FVector(3000.0, 0.0, 50.0), -North), 0.75f, Exact);

    // Two that a pixel stands in, or whose sides lie in one plane: the smaller, whatever order they were chosen in.
    const TArray<FListed> Nested = { Listed(Box(FVector(1000.0, 0.0, 200.0), FVector(200.0, 400.0, 400.0)), 7, 0.5f), Listed(Box(FVector(1000.0, 0.0, 100.0), FVector(200.0)), 8, 0.75f) };
    for (const bool bTurned : { false, true })
    {
        TArray<FListed> Both = Nested;
        if (bTurned) { Both.Swap(0, 1); }
        SortBySize(Both);
        Lines = PackBoxes(Both, FVector::ZeroVector, 0.0f, 1.0f);
        TestEqual(TEXT("of two in one plane the smaller"), Look(FVector(0.0, 0.0, 50.0), North), 0.75f, Exact);
        TestEqual(TEXT("and of two it stands in"), Look(FVector(1000.0, 0.0, 5.0), Up), 0.75f, Exact);
    }

    // The same two without rows: a pixel that stands in one, or on its surface, looks past it.
    TArray<FListed> NoRows = Two;
    for (FListed& B : NoRows) { B.Row = 0; }
    Lines = PackBoxes(NoRows, FVector::ZeroVector, 0.0f, 1.0f);
    TestEqual(TEXT("a box without a row is not met from inside"), Look(FVector(1000.0, 0.0, 50.0), North, 3), 0.75f, Exact);
    TestEqual(TEXT("nor from its own surface"), Look(FVector(1000.0, 0.0, 200.5), FVector(0.1, 0.0, -1.0).GetSafeNormal(), 3), Sky, Exact);

    // An edge, from 9 m off. A rough surface's lobe reaches as far in over it as out: at the edge it sees half of each, and the wider
    // the farther off.
    const float Reach = LobeReach * 0.1f * 0.1f;
    Lines = PackBoxes({ Two[0] }, FVector::ZeroVector, 0.0f, 1.0f);
    TestEqual(TEXT("a smooth surface sees a sharp edge"), Look(FVector(0.0, 0.0, 199.9), North) - Look(FVector(0.0, 0.0, 200.1), North), 0.5f, Exact);
    TestEqual(TEXT("a rougher one half the box at its edge"), Look(FVector(0.0, 0.0, 200.0), North, 0, 0.1f), 0.25f, 1.0e-3f);
    TestEqual(TEXT("and still some of it half the reach past the edge"), Look(FVector(0.0, 0.0, 200.0 + 0.5 * 900.0 * Reach), North, 0, 0.1f), 0.125f, 1.0e-3f);
    TestEqual(TEXT("of which less is left from less far"), Look(FVector(300.0, 0.0, 200.0 + 0.5 * 900.0 * Reach), North, 0, 0.1f), 0.0625f, 1.0e-3f);
    // The same edge in a floor: the lobe is as long as before, but narrow to the sides where the ray leaves flat.
    const FVector Flat = FVector(1.0, 0.0, 0.1).GetSafeNormal();
    auto OnFloor = [&Lines, &Flat](const FVector& Past) { return Neighbours(Lines, FVector(1000.0, 0.0, 100.0) + Past - 1000.0 * Flat, Flat, FVector::UpVector, 0, 0.2f, 0.0f); };
    TestTrue(TEXT("over the box a floor still sees it"), OnFloor(FVector(0.0, 0.0, 130.0)) > 0.05f);
    TestEqual(TEXT("as far beside it no more"), OnFloor(FVector(0.0, 130.0, 0.0)), Sky, Exact);

    // A wall cut in two, looked at where the halves meet: no sky between them, and nothing past their ends.
    TArray<FListed> Halves = { Listed(Box(FVector(1000.0, -500.0, 100.0), FVector(20.0, 1000.0, 200.0)), 0, 0.5f), Listed(Box(FVector(1000.0, 500.0, 100.0), FVector(20.0, 1000.0, 200.0)), 0, 0.5f) };
    CloseSeams(Halves, [](int32, int32) { return true; });
    Lines = PackBoxes(Halves, FVector::ZeroVector, 0.0f, 1.0f);
    TestEqual(TEXT("a wall in two halves has no seam in a rough mirror"), Look(FVector(0.0, 0.0, 100.0), North, 0, 0.1f), 0.5f, Exact);
    TestEqual(TEXT("and ends where it ended"), Look(FVector(0.0, 1000.5, 100.0), North), Sky, Exact);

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
    // A field of 64 turned boxes far from the world's middle, the spots shared out among them.
    const FVector Middle(250000.0, -130000.0, 900.0);
    constexpr float Cold = 3.0f, Warm = 7.0f;
    TArray<FListed> List;
    for (int32 i = 0; i < MaxBoxes; ++i)
    {
        FListed B = Listed(Box(Middle + FVector(2000.0 * (i % 8), 2000.0 * (i / 8), 100.0 * (i % 5)), FVector(300.0, 200.0, 400.0), 7.0 * i), 100 + i, 0.0f);
        for (int32 k = 0; k < NumSides; ++k) { B.Radiance[k] = Cold + (Warm - Cold) * (6 * i + k) / (6.0f * MaxBoxes); }
        for (int32 s = 0; s < MaxListSpots / MaxBoxes; ++s) { B.Spots.Add({ FVector(-1.0, -0.8 + 0.2 * s, 0.9), FVector(0.05, 0.08, 0.05), Warm }); }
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
            const float Place = Neighbours(Lines, From, -Out, -Out, 0, 0.0f, -1.0f);
            Largest = FMath::Max(Largest, FMath::Abs(Cold + Place * (Warm - Cold) - List[i].Radiance[k]));
        }
        const FVector Spot = List[i].Shape.Centre + List[i].Shape.Turn.RotateVector(FVector(-1.0, -0.4, 0.9) * List[i].Shape.Half);
        const FVector Out = SideNormal(List[i].Shape, 0);
        bSpots &= FMath::Abs(Neighbours(Lines, Spot + Out * 50.0, -Out, -Out, 0, 0.0f, 0.0f) - 1.0f) < 1.0e-4f;
    }
    TestTrue(*FString::Printf(TEXT("every side comes back with its radiance (%.6f off)"), Largest), Largest < 1.0e-4f);
    TestTrue(TEXT("and every box with its spots"), bSpots);
    FListed Cool = Listed(Box(FVector::ZeroVector, FVector(100.0)), 0, 5.0f);
    Cool.Spots.Add({ FVector(-1.0, 0.0, 0.0), FVector(0.1), Cold });
    TestEqual(TEXT("a spot colder than every side is the least a mirror may show"), PackBoxes({ Cool }, Middle, Cold, Warm)[0].V[4], 0.0f);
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
    // Here that is up to 3.048; for something hotter the scale bends at 2.28 and reaches up to 9.96, in steps of 1 C.
    auto Ends = [this](const TCHAR* What, const FWarmEnd& End, const float Warm, const float Knee)
    {
        TestEqual(*FString::Printf(TEXT("%s: the warm end"), What), End.Warm, Warm, 1.0e-5f);
        TestEqual(*FString::Printf(TEXT("%s: the bend"), What), End.Knee, Knee, 1.0e-5f);
    };
    Ends(TEXT("something a little warmer is taken in whole"), WarmEnd(1.0f, 2.0f, 2.5f, 0.02f), 2.5f, 1.0f);
    Ends(TEXT("so is something hot"), WarmEnd(1.0f, 2.0f, 8.0f, 0.02f), 8.0f, 1.28f / 7.0f);
    Ends(TEXT("something extreme only up to a limit"), WarmEnd(1.0f, 2.0f, 50.0f, 0.02f), 9.96f, 1.28f / 8.96f);
    Ends(TEXT("the scale is never cut below what it was"), WarmEnd(1.0f, 12.0f, 50.0f, 0.02f), 12.0f, 1.28f / 11.0f);
    Ends(TEXT("and with nothing hotter than that it does not bend"), WarmEnd(1.0f, 12.0f, 12.0f, 0.02f), 12.0f, 1.0f);
    return true;
}

namespace RsMirrorTest
{
    /** A world of cubes and one sensor's list of it, looked at with the shader's search: each thing has a value set of its own
     *  temperature, so a look tells what it met. Black bodies, so nothing around them counts; a look that meets nothing gives Nothing. */
    struct FSmallWorld
    {
        static constexpr float Nothing = -1.0f;
        RealisticSensorsTests::FControllerFixture Fx;
        UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));   // 1 m
        TArray<FNeighbourList::FSource> Sources;
        TArray<float> Values;
        FNeighbourList List;
        USceneCaptureComponent2D* Capture = nullptr;
        FVector Camera = FVector(0.0, 0.0, 200.0);
        TArray<Branch::FLine> Lines;
        Branch::FShineValues Shine;
        TMap<const AActor*, TArray<Use::FDrawnSpot>> Spots;   // what is warm on an actor in use
        FSun Sun;

        FSmallWorld()
        {
            Values.SetNumZeroed(Branch::LineFloats);
            Capture = NewObject<USceneCaptureComponent2D>(Fx.HostActor);
        }

        template <typename T> T* Add(const FVector& At, const FVector& Size, const float T_C, const double Yaw_deg = 0.0)
        {
            AActor* const Actor = Fx.World->SpawnActor<AActor>();
            T* const Mesh = NewObject<T>(Actor);
            if constexpr (std::is_base_of_v<UStaticMeshComponent, T>) { Mesh->SetStaticMesh(Cube); }
            Actor->SetRootComponent(Mesh);
            Mesh->SetMobility(EComponentMobility::Movable);
            Mesh->SetWorldTransform(FTransform(FRotator(0.0, Yaw_deg, 0.0), At, Size / 100.0));
            Mesh->RegisterComponent();
            const int32 Line = Values.Num() / Branch::LineFloats;
            Values.AddZeroed(Branch::LineFloats);
            Values[Line * Branch::LineFloats] = 1.0f;
            Values[Line * Branch::LineFloats + 4] = T_C;
            FNeighbourList::FSource& Source = Sources.AddDefaulted_GetRef();
            Source.Mesh = Mesh;
            Source.Row = Sources.Num();
            Source.SlotLines.Emplace(0, Branch::FCell{ 0, Line });
            return Mesh;
        }

        /** The next capture's list. @return How many pieces of ground it joined. */
        int64 Next(FNeighbourList& Of)
        {
            const int64 Before = FNeighbourList::GetNumJoined();
            Shine = Branch::FShineValues();
            FThermalRadianceModel Radiance;
            Radiance.InitRGrey();
            Shine.ReflectedCold = Radiance.EnvEndpoint(-60.0f);
            Shine.ReflectedWarm = Radiance.EnvEndpoint(15.0f);
            Shine.Ground = 1.0f;
            const FTerrain Terrain(*Fx.World);
            Lines = Of.Build({ Camera, Values, Sun, 15.0f, Spots, Capture, [&Terrain](const FVector& From, double& OutTop) { return Terrain.HeightUnder(From, OutTop); }, Terrain.GetState() }, Shine);
            return FNeighbourList::GetNumJoined() - Before;
        }
        int64 Next() { return Next(List); }

        /** The temperature met from a point, °C; Nothing for none. */
        float Look(const FVector& From, const FVector& Toward) const
        {
            const float Place = Lines.Num() > 0 ? Neighbours(Lines, From, Toward.GetSafeNormal(), Toward.GetSafeNormal(), 0, 0.0f, -1.0f) : -1.0f;
            if (Place < 0.0f) { return Nothing; }
            FThermalRadianceModel Radiance;
            Radiance.InitRGrey();
            return Radiance.ApparentTempC(FMath::Lerp(Shine.ReflectedCold, Shine.ReflectedWarm, Place));
        }
        float LookNorth(const double Y, const double Z = 50.0) const { return Look(FVector(-500.0, Y, Z), FVector::ForwardVector); }
    };
}

// Several worlds alive at once: what another plugin logs when a second one is created is not this test's finding.
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorWorldTest, RealisticSensorsTests::FRSJudgesOwnLogLinesTest, "RealisticSensors.Thermal.Mirror.World", RsMirrorTest::TestFlags)
bool FRSThermalMirrorWorldTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    using namespace RsMirrorTest;
    constexpr float Near = 0.05f, Nothing = FSmallWorld::Nothing;
    FSmallWorld W;
    if (!TestNotNull(TEXT("precondition: the engine's cube"), W.Cube)) { return false; }
    // Three cubes in a row, 10 m apart; ten on the next piece of ground, one component; a pavement; a canopy 3 m over it.
    UStaticMeshComponent* const A = W.Add<UStaticMeshComponent>(FVector(500.0, 0.0, 50.0), FVector(100.0), 20.0f);
    UStaticMeshComponent* const B = W.Add<UStaticMeshComponent>(FVector(500.0, 1000.0, 50.0), FVector(100.0), 25.0f);
    UStaticMeshComponent* const C = W.Add<UStaticMeshComponent>(FVector(500.0, 1900.0, 50.0), FVector(100.0), 30.0f);
    UInstancedStaticMeshComponent* const Many = W.Add<UInstancedStaticMeshComponent>(FVector(500.0, 2500.0, 50.0), FVector(100.0), 35.0f);
    for (int32 i = 0; i < 4; ++i) { Many->AddInstance(FTransform(FVector(0.0, 300.0 * i, 0.0))); }
    UStaticMeshComponent* const Pavement = W.Add<UStaticMeshComponent>(FVector(0.0, 0.0, -5.0), FVector(10000.0, 10000.0, 10.0), 12.0f);
    W.Add<UStaticMeshComponent>(FVector(500.0, -1000.0, 150.0), FVector(400.0, 400.0, 10.0), 5.0f);
    W.List.Gather(W.Sources);
    TestTrue(TEXT("the first list joins"), W.Next() > 0);
    TestEqual(TEXT("a cube is met"), W.LookNorth(0.0), 20.0f, Near);
    TestEqual(TEXT("an instance is met"), W.LookNorth(2800.0), 35.0f, Near);
    TestEqual(TEXT("the pavement is the ground, no box"), W.Look(FVector(-500.0, 500.0, 50.0), FVector(1.0, 0.0, -1.0)), Nothing);
    TestEqual(TEXT("a canopy seen from above is one"), W.Look(FVector(500.0, -1000.0, 50.0), FVector::UpVector), 5.0f, Near);
    TestEqual(TEXT("nothing changed, nothing is joined"), W.Next(), static_cast<int64>(0));

    // The order the world lists its things in, and a second sensor.
    const TArray<Branch::FLine> Was = W.Lines;
    FNeighbourList Second;
    Algo::Reverse(W.Sources);
    Second.Gather(W.Sources);
    TestEqual(TEXT("a second sensor joins nothing again"), W.Next(Second), static_cast<int64>(0));
    TestTrue(TEXT("and has the same list, though the world was listed backward"), Was.Num() == W.Lines.Num() && FMemory::Memcmp(Was.GetData(), W.Lines.GetData(), Was.Num() * sizeof(Branch::FLine)) == 0);

    // Hidden: by the game, by its component, by the capture's lists.
    A->GetOwner()->SetActorHiddenInGame(true);
    TestTrue(TEXT("one change joins one piece of ground"), W.Next() <= 1);
    TestEqual(TEXT("a hidden actor stands in no mirror"), W.LookNorth(0.0), Nothing);
    TestEqual(TEXT("the others do"), W.LookNorth(1000.0), 25.0f, Near);
    A->GetOwner()->SetActorHiddenInGame(false);
    W.Capture->HiddenActors.Add(B->GetOwner());
    W.Next();
    TestEqual(TEXT("one shown again does"), W.LookNorth(0.0), 20.0f, Near);
    TestEqual(TEXT("one on the capture's hidden list does not"), W.LookNorth(1000.0), Nothing);
    W.Capture->HiddenActors.Reset();
    W.Capture->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
    W.Capture->ShowOnlyComponents.Add(B);
    W.Next();
    TestTrue(TEXT("of a show-only list what is on it"), W.LookNorth(0.0) == Nothing && FMath::IsNearlyEqual(W.LookNorth(1000.0), 25.0f, Near));
    W.Capture->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_LegacySceneCapture;
    W.Next();

    // Added, taken away, moved.
    Many->RemoveInstance(1);   // the last one takes its number
    Many->AddInstance(FTransform(FVector(0.0, 1500.0, 0.0)));
    TestEqual(TEXT("one piece of ground is joined again"), W.Next(), static_cast<int64>(2));   // 2800 lies on one, 4000 on the next
    TestEqual(TEXT("an instance taken away is gone"), W.LookNorth(2800.0), Nothing);
    TestEqual(TEXT("the one that took its number stays"), W.LookNorth(3400.0), 35.0f, Near);
    TestEqual(TEXT("a new one is there"), W.LookNorth(4000.0), 35.0f, Near);
    C->SetWorldLocation(FVector(500.0, -400.0, 50.0));
    TestEqual(TEXT("a thing that moves: the ground it left is joined again"), W.Next(), static_cast<int64>(1));
    TestTrue(TEXT("and it stands where it went"), W.LookNorth(1900.0) == Nothing && FMath::IsNearlyEqual(W.LookNorth(-400.0), 30.0f, Near));
    C->SetWorldLocation(FVector(500.0, 1500.0, 50.0));
    TestEqual(TEXT("moving on, no ground"), W.Next(), static_cast<int64>(0));
    TestEqual(TEXT("and it stands there"), W.LookNorth(1500.0), 30.0f, Near);
    B->DestroyComponent();
    W.Next();
    TestEqual(TEXT("one destroyed is gone"), W.LookNorth(1000.0), Nothing);
    Pavement->SetVisibility(false);   // on another piece of ground than the canopy, which is not joined again
    W.Next();
    TestEqual(TEXT("without the pavement the canopy is the ground"), W.Look(FVector(500.0, -1000.0, 50.0), FVector::UpVector), Nothing);
    Pavement->SetVisibility(true);
    W.Next();
    TestEqual(TEXT("and with it again a canopy"), W.Look(FVector(500.0, -1000.0, 50.0), FVector::UpVector), 5.0f, Near);
    Pavement->SetWorldLocation(FVector(0.0, 0.0, -25.0));   // it stands alone from now on
    W.Next();
    TestEqual(TEXT("a pavement that moved is still what lies under the canopy"), W.Look(FVector(500.0, -1000.0, 50.0), FVector::UpVector), 5.0f, Near);
    TestEqual(TEXT("and still the ground, no box"), W.Look(FVector(-500.0, 500.0, 50.0), FVector(1.0, 0.0, -1.0)), Nothing);

    // All of them warmer by the same: the boxes take the new temperatures and stay.
    for (int32 i = 1; i < W.Values.Num() / Branch::LineFloats; ++i) { W.Values[i * Branch::LineFloats + 4] += 6.0f; }
    TestEqual(TEXT("a day that warms everything joins nothing again"), W.Next(), static_cast<int64>(0));
    TestEqual(TEXT("and is seen"), W.LookNorth(0.0), 26.0f, Near);

    // A wall of 60 m, turned by a degree and a half: 77 cm at its end, and its middle stays.
    FSmallWorld Turning;
    UStaticMeshComponent* const Wall = Turning.Add<UStaticMeshComponent>(FVector(1000.0, 0.0, 200.0), FVector(20.0, 6000.0, 400.0), 20.0f);
    Turning.List.Gather(Turning.Sources);
    Turning.Next();
    const FVector AtEnd(500.0, 2950.0, 200.0);
    TestEqual(TEXT("precondition: a ray past the wall's end"), Turning.Look(AtEnd + FVector(480.0, 60.0, 0.0), FVector::ForwardVector), Nothing);
    Wall->SetWorldRotation(FRotator(0.0, 1.5, 0.0));
    Turning.Next();
    TestEqual(TEXT("a turned wall's end is no longer where it was"), Turning.Look(FVector(950.0, 2950.0, 200.0), FVector::ForwardVector), Nothing);   // between where it is and where it was
    TestEqual(TEXT("and met there"), Turning.Look(FVector(890.0, 2950.0, 200.0), FVector::ForwardVector), 20.0f, Near);

    // A wall of 6 x 3 m of plates of 1 m, a door 6 C warmer in it, a window 5 C colder, a vent and a hidden plate.
    FSmallWorld Front;
    for (int32 y = 0; y < 6; ++y) { for (int32 z = 0; z < 3; ++z) { if (!(y == 1 && z < 2) && !(y == 4 && z == 1)) { Front.Add<UStaticMeshComponent>(FVector(500.0, 100.0 * y + 50.0, 100.0 * z + 50.0), FVector(20.0, 100.0, 100.0), 12.0f); } } }
    Front.Add<UStaticMeshComponent>(FVector(500.0, 150.0, 100.0), FVector(10.0, 100.0, 200.0), 18.0f);
    Front.Add<UStaticMeshComponent>(FVector(500.0, 450.0, 150.0), FVector(10.0, 100.0, 100.0), 7.0f);
    Front.Add<UStaticMeshComponent>(FVector(490.0, 250.0, 150.0), FVector(10.0, 30.0, 30.0), 19.0f);
    Front.Add<UStaticMeshComponent>(FVector(505.0, 350.0, 50.0), FVector(8.0, 80.0, 80.0), 18.5f);
    Front.List.Gather(Front.Sources);
    Front.Next();
    TestEqual(TEXT("precondition: the wall is one box with two spots"), static_cast<int32>(Front.Lines[FirstBoxLine].V[13]), 2);
    TestEqual(TEXT("a door is seen at its own temperature"), Front.LookNorth(150.0, 100.0), 18.0f, Near);
    TestEqual(TEXT("and a window"), Front.LookNorth(450.0, 150.0), 7.0f, Near);
    TestEqual(TEXT("a vent and a plate behind the wall only in its mean"), Front.LookNorth(250.0, 150.0), Front.LookNorth(350.0, 50.0), Near);
    TestTrue(TEXT("and that is near the wall's own"), FMath::Abs(Front.LookNorth(50.0, 50.0) - 12.0f) < 0.5f);
    for (int32 i = 1; i < Front.Values.Num() / Branch::LineFloats; ++i) { float& T_C = Front.Values[i * Branch::LineFloats + 4]; if (T_C > 17.9f && T_C < 18.1f) { T_C = 14.5f; } }
    Front.Next();
    const float Between_C = Front.LookNorth(50.0, 50.0);
    TestEqual(TEXT("a door 2.5 C warmer than its wall is half on its way in"), Front.LookNorth(150.0, 100.0), 0.5f * (Between_C + 14.5f), Near);

    // A front of 12 x 6 m of plates of 12 C with 192 vents of 45 cm at 18 C on its upper part, too small to be seen, and a door in
    // its foot. Made of the vents' material the door is seen for itself; the vents stay in the wall's mean.
    auto UpperWall_C = [&](const bool bDoorOfVents)
    {
        FSmallWorld Vented;
        Vented.Camera = FVector(-800.0, 600.0, 200.0);
        auto Put = [&Vented](const FVector& At, const FVector& Size, const float T_C, const int32 Line)
        {
            Vented.Add<UStaticMeshComponent>(At, Size, T_C);
            Vented.Sources.Last().SlotLines[0].Value.Line = Line;   // one material: one line
        };
        constexpr int32 Wall = 1, Vents = 2;   // of the first two things
        Put(FVector(500.0, 50.0, 50.0), FVector(20.0, 100.0, 100.0), 12.0f, Wall);
        Put(FVector(495.0, 250.0, 100.0), FVector(20.0, 100.0, 200.0), 18.0f, bDoorOfVents ? Vents : Wall);
        for (int32 y = 0; y < 12; ++y)
        {
            for (int32 z = 0; z < 6; ++z)
            {
                if ((y > 0 || z > 0) && !(y == 2 && z < 2)) { Put(FVector(500.0, 100.0 * y + 50.0, 100.0 * z + 50.0), FVector(20.0, 100.0, 100.0), 12.0f, Wall); }
                for (int32 k = 0; z >= 2 && k < 4; ++k) { Put(FVector(488.0, 100.0 * y + 25.0 + 50.0 * (k & 1), 100.0 * z + 25.0 + 50.0 * (k >> 1)), FVector(10.0, 45.0, 45.0), 18.0f, Vents); }
            }
        }
        Vented.List.Gather(Vented.Sources);
        Vented.Next();
        if (bDoorOfVents) { TestEqual(TEXT("precondition: the door is seen for itself"), Vented.LookNorth(250.0, 100.0), 18.0f, Near); }
        return Vented.LookNorth(850.0, 400.0);
    };
    const float WithVents_C = UpperWall_C(false);
    TestTrue(TEXT("precondition: the vents warm the wall they sit in"), WithVents_C > 14.0f && WithVents_C < 14.5f);
    TestEqual(TEXT("and as much when a door is of their material"), UpperWall_C(true), WithVents_C, 0.1f);

    // A wall over the border of two pieces of ground, a cold window on either side of it: each half reaches into the other.
    FSmallWorld Border;
    for (int32 y = 0; y < 20; ++y) { for (int32 z = 0; z < 3; ++z) { Border.Add<UStaticMeshComponent>(FVector(500.0, 1000.0 + 100.0 * y + 50.0, 100.0 * z + 50.0), FVector(20.0, 100.0, 100.0), z == 1 && (y == 9 || y == 10) ? 7.0f : 12.0f); } }
    Border.List.Gather(Border.Sources);
    Border.Next();
    TestTrue(TEXT("a window beside the border is seen on both halves"), FMath::IsNearlyEqual(Border.LookNorth(1960.0, 150.0), 7.0f, Near) && FMath::IsNearlyEqual(Border.LookNorth(2040.0, 150.0), 7.0f, Near));

    // 80 posts round the camera, each farther than the last: more than the list holds. What it holds last is not there in full.
    FSmallWorld Posts;
    Posts.Camera = FVector(0.0, 0.0, 150.0);
    for (int32 i = 0; i < 80; ++i)
    {
        const double Turn = UE_DOUBLE_TWO_PI * i / 80.0, Away = 1500.0 + 40.0 * i;
        Posts.Add<UStaticMeshComponent>(FVector(Away * FMath::Cos(Turn), Away * FMath::Sin(Turn), 100.0), FVector(50.0, 50.0, 200.0), 20.0f);
    }
    Posts.List.Gather(Posts.Sources);
    Posts.Next();
    auto MirroredOf = [&Posts](const int32 i)
    {
        const double Turn = UE_DOUBLE_TWO_PI * i / 80.0;
        const FVector Toward(FMath::Cos(Turn), FMath::Sin(Turn), 0.0);
        return Neighbours(Posts.Lines, FVector(0.0, 0.0, 100.0), Toward, Toward, 0, 0.0f, 0.0f);   // before nothing: a place of 0
    };
    const float Whole = MirroredOf(0), Partly = MirroredOf(40), Less = MirroredOf(55);
    TestTrue(TEXT("precondition: of 80 posts the nearest is mirrored"), Whole > 0.5f);
    TestEqual(TEXT("one past the list is not"), MirroredOf(79), 0.0f);
    TestTrue(*FString::Printf(TEXT("and of those between them the farther the less: %.2f and %.2f of it"), Partly / Whole, Less / Whole), Partly < 0.95f * Whole && Less < 0.7f * Partly && Less > 0.0f);

    // A car in use, half bare metal and half paint, the metal first: its grille is warmer in a mirror than the side it lies on, by
    // night and in the sun, and by as much of its rise as the paint sends.
    FSmallWorld Used;
    UStaticMeshComponent* const Car = Used.Add<UStaticMeshComponent>(FVector(500.0, 0.0, 50.0), FVector(100.0), 15.0f);
    Used.Values[Branch::LineFloats] = 0.1f;
    Used.Values.AddZeroed(Branch::LineFloats);
    float* const Paint = &Used.Values[2 * Branch::LineFloats];
    Paint[0] = 1.0f;
    Paint[4] = 15.0f;
    constexpr int32 MetalColumn = 3, PaintColumn = 4;
    Used.Sources[0].SlotLines[0].Value.Column = MetalColumn;
    Used.Sources[0].SlotLines.Emplace(0, Branch::FCell{ PaintColumn, 2 });
    Used.Sources[0].bInUse = true;
    Use::FDrawnSpot& Grille = Used.Spots.Add(Car->GetOwner()).AddDefaulted_GetRef();
    Grille.World.SetLocation(FVector(450.0, 0.0, 50.0));
    Grille.HalfExtent_cm = FVector(10.0);
    Grille.Shape = EThermalUseShape::Box;
    Grille.Rise_C = 20.0f;
    Used.List.Gather(Used.Sources);
    Used.Next();
    FThermalRadianceModel Radiance;
    Radiance.InitRGrey();
    auto Sends = [&](const double Y) { return Radiance.EnvEndpoint(Used.LookNorth(Y)); };
    TestTrue(TEXT("precondition: the car is met beside its grille"), Used.LookNorth(40.0) != Nothing);
    const float Warmer = 0.55f * (Radiance.EnvEndpoint(35.0f) - Radiance.EnvEndpoint(15.0f));   // of half metal and half paint
    TestEqual(TEXT("a grille stands in a mirror by the rise of all the car's materials"), Sends(0.0) - Sends(40.0), Warmer, 0.02f * Warmer);
    const float PaintWarmer = 0.5f * (Radiance.EnvEndpoint(35.0f) - Radiance.EnvEndpoint(15.0f));
    Grille.OnlyColumn = PaintColumn;
    Used.Next();
    TestEqual(TEXT("one that warms the paint alone, by the paint's half"), Sends(0.0) - Sends(40.0), PaintWarmer, 0.02f * PaintWarmer);
    Grille.OnlyColumn = 9;
    Used.Next();
    TestEqual(TEXT("and one for a material the car has not, not at all"), Used.LookNorth(0.0), Used.LookNorth(40.0), Near);
    Grille.OnlyColumn = INDEX_NONE;
    Paint[1] = 0.8f;
    Paint[5] = 0.02f;
    Used.Sun.Toward = FVector(-1.0, 0.0, 0.2).GetSafeNormal();
    Used.Sun.Visibility = 1000.0f;   // 16 C on what faces the sun
    Used.Next();
    TestTrue(TEXT("precondition: the sun warms that side"), Used.LookNorth(40.0) > 17.0f);
    TestTrue(TEXT("and in the sun the grille is still the warmer by its rise"), Sends(0.0) - Sends(40.0) > Warmer);

    // A crowd: each person is a thing, and between two there is nothing.
    if (USkeletalMesh* const Person = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube")))
    {
        FSmallWorld Crowd;
        UInstancedSkinnedMeshComponent* const People = Crowd.Add<UInstancedSkinnedMeshComponent>(FVector(500.0, 0.0, 0.0), FVector(100.0), 33.0f);
        People->SetSkinnedAssetAndUpdate(Person);
        for (int32 i = 0; i < 3; ++i) { People->AddInstance(FTransform(FVector(0.0, 1000.0 * i, 0.0)), 0); }
        Crowd.List.Gather(Crowd.Sources);
        Crowd.Next();
        const double Z = Person->GetBounds().Origin.Z, Y = Person->GetBounds().Origin.Y;
        TestEqual(TEXT("a person of a crowd is met"), Crowd.LookNorth(1000.0 + Y, Z), 33.0f, Near);
        TestEqual(TEXT("between two of them nothing is"), Crowd.LookNorth(500.0 + Y, Z), Nothing);
    }
    return true;
}

#if WITH_EDITOR
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorChangesTest, RealisticSensorsTests::FRSJudgesOwnLogLinesTest, "RealisticSensors.Thermal.Mirror.Changes", RsMirrorTest::TestFlags)
bool FRSThermalMirrorChangesTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    using namespace RsMirrorTest;
    constexpr float Near = 0.05f, Nothing = FSmallWorld::Nothing;

    // A thing of no size, one of 10 cm, one of 1200 m and three instances, two of them in a pool; then each of a size that shows.
    FSmallWorld W;
    if (!TestNotNull(TEXT("precondition: the engine's cube"), W.Cube)) { return false; }
    UStaticMeshComponent* const Flat = W.Add<UStaticMeshComponent>(FVector(500.0, 0.0, 50.0), FVector(0.0), 20.0f);
    UStaticMeshComponent* const Small = W.Add<UStaticMeshComponent>(FVector(500.0, 1000.0, 50.0), FVector(10.0), 25.0f);
    UStaticMeshComponent* const Huge = W.Add<UStaticMeshComponent>(FVector(500.0, 1500.0, 50.0), FVector(120000.0, 100.0, 100.0), 30.0f);
    UInstancedStaticMeshComponent* const Pool = W.Add<UInstancedStaticMeshComponent>(FVector(500.0, 2500.0, 50.0), FVector(100.0), 35.0f);
    Pool->AddInstance(FTransform::Identity);
    for (int32 i = 1; i < 3; ++i) { Pool->AddInstance(FTransform(FQuat::Identity, FVector(0.0, 300.0 * i, 0.0), FVector::ZeroVector)); }
    W.List.Gather(W.Sources);
    W.Next();
    const FString Report = W.List.TakeReport();
    TestTrue(*FString::Printf(TEXT("one stands around, five do not fit, each counted once: %s"), *Report),
        Report.StartsWith(TEXT("1 thing(s) stand around")) && Report.Contains(TEXT("left out: 4 smaller than 15 cm, 1 longer than")));
    TestTrue(TEXT("precondition: what does not fit is in no mirror"), W.LookNorth(0.0) == Nothing && W.LookNorth(1000.0) == Nothing && W.LookNorth(1500.0) == Nothing
        && W.LookNorth(2800.0) == Nothing && FMath::IsNearlyEqual(W.LookNorth(2500.0), 35.0f, Near));
    for (UStaticMeshComponent* const One : { Flat, Small, Huge }) { One->SetWorldScale3D(FVector::OneVector); }
    Pool->UpdateInstanceTransform(1, FTransform(FVector(0.0, 300.0, 0.0)));   // where it was
    Pool->UpdateInstanceTransform(2, FTransform(FVector(0.0, 1000.0, 0.0)));  // elsewhere
    W.Next();
    TestEqual(TEXT("a thing scaled up from nothing is there"), W.LookNorth(0.0), 20.0f, Near);
    TestEqual(TEXT("one grown past 15 cm"), W.LookNorth(1000.0), 25.0f, Near);
    TestEqual(TEXT("one shrunk below 1000 m"), W.LookNorth(1500.0), 30.0f, Near);
    TestEqual(TEXT("an instance scaled up in its place"), W.LookNorth(2800.0), 35.0f, Near);
    TestEqual(TEXT("and one put elsewhere"), W.LookNorth(3500.0), 35.0f, Near);
    TestEqual(TEXT("and nothing is joined after that"), W.Next(), static_cast<int64>(0));

    // A canopy of 25 C, seen from the ground up; the landscape under it comes in later, is lifted over it, sinks back and goes.
    FSmallWorld Land;
    Land.Camera = FVector(-1500.0, 0.0, 800.0);
    Land.Add<UStaticMeshComponent>(FVector(500.0, 0.0, 400.0), FVector(1200.0, 1200.0, 30.0), 25.0f);
    Land.List.Gather(Land.Sources);
    auto Underside = [&Land] { return Land.Look(FVector(300.0, 0.0, 250.0), FVector::UpVector); };
    Land.Next();
    TestEqual(TEXT("precondition: with nothing under it a canopy is the ground"), Underside(), Nothing);
    TestEqual(TEXT("precondition: a world without a landscape has no terrain"), FTerrain(*Land.Fx.World).GetState(), static_cast<uint64>(0));
    constexpr int32 Quads = 7, Verts = Quads + 1;
    ALandscape* const Landscape = Land.Fx.World->SpawnActor<ALandscape>(FVector(-3500.0, -3500.0, 100.0), FRotator::ZeroRotator);
    Landscape->SetActorScale3D(FVector(1000.0, 1000.0, 100.0));
    TMap<FGuid, TArray<uint16>> Heights;
    Heights.Add(FGuid()).Init(LandscapeDataAccess::GetTexHeight(0.0f), Verts * Verts);
    TMap<FGuid, TArray<FLandscapeImportLayerInfo>> Layers;
    Layers.Add(FGuid());
    Landscape->Import(FGuid::NewGuid(), 0, 0, Quads, Quads, 1, Quads, Heights, nullptr, Layers, ELandscapeImportAlphamapType::Additive, TArrayView<const FLandscapeLayer>());
    double Top = 0.0;
    if (!TestTrue(TEXT("precondition: the landscape is found under a point"), FTerrain(*Land.Fx.World).HeightUnder(FVector(500.0, 0.0, 300.0), Top) && FMath::IsNearlyEqual(Top, 100.0, 1.0))) { return false; }
    const uint64 There = FTerrain(*Land.Fx.World).GetState();
    TestEqual(TEXT("a landscape that stays as it is, is the same"), FTerrain(*Land.Fx.World).GetState(), There);
    Land.Next();
    TestEqual(TEXT("over a landscape that came in it is a canopy"), Underside(), 25.0f, Near);
    Landscape->ForEachComponent<USceneComponent>(false, [](USceneComponent* const Part) { Part->SetMobility(EComponentMobility::Movable); });   // a static one is not moved
    Landscape->SetActorLocation(FVector(-3500.0, -3500.0, 700.0));
    TestTrue(TEXT("precondition: the landscape was lifted"), FTerrain(*Land.Fx.World).HeightUnder(FVector(500.0, 0.0, 1000.0), Top) && FMath::IsNearlyEqual(Top, 700.0, 1.0));
    Land.Next();
    TestEqual(TEXT("not with the landscape over it"), Underside(), Nothing);
    Landscape->SetActorLocation(FVector(-3500.0, -3500.0, 100.0));
    Land.Next();
    TestEqual(TEXT("again with it back"), Underside(), 25.0f, Near);
    Landscape->Destroy();
    Land.Next();
    TestEqual(TEXT("and not once it is gone"), Underside(), Nothing);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorFrameScaleTest, "RealisticSensors.Thermal.Mirror.FrameScale", RsMirrorTest::TestFlags)
bool FRSThermalMirrorFrameScaleTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorTest;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* const Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* const Climate = NewObject<UThermalClimateProfile>(Fx.World);
    Climate->AirTemperatureMean_C = 10.0f;
    Climate->AirTemperatureRange_C = 0.0f;
    Climate->CloudCover_frac = 0.0f;
    Subsys->DefaultClimateProfile = Climate;
    AActor* const Actor = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* const Mesh = NewObject<UStaticMeshComponent>(Actor);
    Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    Mesh->SetMaterial(0, RealisticSensorsTests::MakeSwitchedMaterial(TEXT("RsMirrorTestSwitched")));
    Actor->SetRootComponent(Mesh);
    Mesh->SetWorldLocation(FVector(500.0, 0.0, 0.0));
    Actor->Tags.Add(TEXT("RS_Thermal=30,1"));   // a value set of its own
    Mesh->RegisterComponent();

    UThermalSensor* const Sensor = NewObject<UTestQueuedThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Sensor->Config.ShineStrength = 1.0f;
    Sensor->Config.bMirrorNeighbours = true;
    Sensor->Config.AbsorptionDetailStrength = 0.0f;
    AddExpectedMessagePlain(TEXT("before their thermal side took their own roughness"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);   // the test's material
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    FSensorTimingInfo Timing;
    Timing.FrameNumber = 7;
    Sensor->RecordFrameSettings(Timing.FrameNumber);
    Sensor->PrepareCapture(Timing);
    TestEqual(TEXT("precondition: the cube has a value set"), Sensor->ApplyMaterialModeBindingToActor(Actor), EThermalBindOutcome::Bound);
    Sensor->ResolveBranchRows(*Fx.World);
    Sensor->UpdateBranchWorldRows(*Fx.World);

    // A cube 20 C warmer than anything in the surroundings: the scale must stretch for it, and the frame's copy with it.
    Branch::FSceneValues Scene;
    Scene.Shine = Sensor->BranchShine;
    TArray<float> Values;
    Values.SetNumZeroed((1 + Sensor->BranchLineMIDs.Num()) * Branch::LineFloats);
    for (int32 i = 1; i <= Sensor->BranchLineMIDs.Num(); ++i)
    {
        Values[i * Branch::LineFloats] = 1.0f;
        Values[i * Branch::LineFloats + 4] = 30.0f;
    }
    const TArray<float> Around = Sensor->ListNeighbours(Values, Scene, {}, Timing.FrameNumber);
    if (!TestTrue(TEXT("precondition: the cube is listed"), Around.Num() > 0)) { return false; }
    FThermalFrameSettings Copy;
    TestTrue(TEXT("the frame's copy is there"), Sensor->CapturedFrames.Take(Timing.FrameNumber, Copy));
    const float Place = Neighbours(MakeArrayView(reinterpret_cast<const Branch::FLine*>(Around.GetData()), Around.Num() / Branch::LineFloats),
        FVector::ZeroVector, FVector::ForwardVector, FVector::ForwardVector, 0, 0.0f, 0.0f);
    FThermalRadianceModel Radiance;
    Radiance.InitRGrey();
    TestEqual(TEXT("a pixel that mirrors the cube is decoded as the cube"), Radiance.ApparentTempC(FMath::Lerp(Copy.ReflectedCold, Copy.ReflectedWarm, Place)), 30.0f, 0.02f);
    TestEqual(TEXT("and its place does not bend"), Copy.ReflectedKnee, 1.0f);

    // The cube hot: the pass bends the places it stores, and the frame's copy says where.
    for (int32 i = 1; i <= Sensor->BranchLineMIDs.Num(); ++i) { Values[i * Branch::LineFloats + 4] = 150.0f; }
    Timing.FrameNumber = 8;
    Sensor->RecordFrameSettings(Timing.FrameNumber);
    Sensor->ListNeighbours(Values, Scene, {}, Timing.FrameNumber);
    TestTrue(TEXT("the next frame's copy is there"), Sensor->CapturedFrames.Take(Timing.FrameNumber, Copy));
    TestTrue(*FString::Printf(TEXT("a hot cube bends the scale (at %.3f)"), Copy.ReflectedKnee), Copy.ReflectedKnee > 0.0f && Copy.ReflectedKnee < 0.625f);
    TestEqual(TEXT("the pass bends where the frame's copy says"), Values[Branch::ShineTexel * 4 + 3], Copy.ReflectedKnee);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalMirrorHotThingTest, "RealisticSensors.Thermal.Mirror.HotThing", RsMirrorTest::TestFlags)
bool FRSThermalMirrorHotThingTest::RunTest(const FString& Parameters)
{
    using namespace RsMirrorTest;
    // A sky of -60 C, air and ground of 15 C, a cube of 150 C.
    FSmallWorld W;
    if (!TestNotNull(TEXT("precondition: the engine's cube"), W.Cube)) { return false; }
    W.Add<UStaticMeshComponent>(FVector(500.0, 0.0, 50.0), FVector(100.0), 150.0f);
    W.List.Gather(W.Sources);
    W.Next();
    if (!TestEqual(TEXT("precondition: the cube is mirrored as hot as it is"), W.LookNorth(0.0), 150.0f, 0.05f)) { return false; }
    const float Cube = Neighbours(W.Lines, FVector(-500.0, 0.0, 50.0), FVector::ForwardVector, FVector::ForwardVector, 0, 0.0f, -1.0f);
    TArray<float> Line;
    Line.SetNumZeroed(Branch::LineFloats);
    Branch::PackSurroundings(Line, W.Shine);
    const float Knee = Line[Branch::ShineTexel * 4 + 3];

    // Two pixels as the thermal pass writes them: a road of 9 C that mirrors the cube with a share of 0.2, and a perfect mirror of the air.
    FFrameInput In;
    In.Settings.SourceMode = EThermalSourceMode::Material;
    In.Settings.ShineStrength = 1.0f;
    In.Settings.bExportAllDebugChannels = true;
    In.Settings.ReflectedCold = W.Shine.ReflectedCold;
    In.Settings.ReflectedWarm = W.Shine.ReflectedWarm;
    In.Settings.ReflectedKnee = W.Shine.ReflectedKnee;
    In.Pixels = RealisticSensorsTests::MakeHdr16ReadbackFrame({ RealisticSensorsTests::ThermalMirrorPixel(9.0f, 0.8f, Cube, Knee),
        RealisticSensorsTests::ThermalMirrorPixel(9.0f, 0.0f, W.Shine.Ground, Knee) }, 2, 1);
    In.Memory = MakeShared<FFrameMemory, ESPMode::ThreadSafe>();
    TArray<float> Read = { 0.0f, 0.0f };
    int32 Channels = 0;
    for (const FSensorFrameRecord& R : ComputeFrame(MoveTemp(In)).Records)
    {
        if (R.Channel != TEXT("debug_surface_temp") && R.Channel != TEXT("debug_apparent_minus_surface")) { continue; }
        ++Channels;
        for (int32 i = 0; i < 2; ++i) { Read[i] += R.Payload->GetHdr()[i].R; }
    }
    if (!TestEqual(TEXT("precondition: the picture's channels"), Channels, 2)) { return false; }
    // (0.8 * 282.15^4 + 0.2 * 423.15^4)^(1/4) - 273.15
    TestEqual(TEXT("a road of 9 C with a fifth of 150 C in it"), Read[0], 54.2f, 1.0f);
    TestEqual(TEXT("a mirror of the air reads the air"), Read[1], 15.0f, 0.1f);
    AddInfo(FString::Printf(TEXT("the road reads %.2f C, the mirror of the air %.2f C; the scale ends at %.1f C and bends at %.4f"), Read[0], Read[1],
        [&W] { FThermalRadianceModel Radiance; Radiance.InitRGrey(); return Radiance.ApparentTempC(W.Shine.ReflectedWarm); }(), Knee));
    return true;
}
#endif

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
        FString::Printf(TEXT("static const int MirrorSpotBase = %d;"), SpotBase),
        FString::Printf(TEXT("static const float MirrorRankStepCm = %.3f;"), RankStep_cm),
        FString::Printf(TEXT("static const int MirrorFirstBoxLine = %d;"), FirstBoxLine),
        FString::Printf(TEXT("static const int MirrorFirstSpotLine = %d;"), FirstSpotLine),
        FString::Printf(TEXT("static const float MirrorLobeReach = %.1f;"), LobeReach),
        FString::Printf(TEXT("static const float MirrorWholeShare = %.2f;"), WholeShare),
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
