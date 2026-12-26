// ThermalPrintTests.cpp — prints, the warmth a touch leaves behind (RS ADR-0063; Thermal/ThermalPrint.h, ThermalUse.h,
// UThermalUseComponent, UThermalWorldSubsystem::AddThermalPrint, add_thermal_print).
//
//   .Pull       the packed lines, read as the shader reads them, against a plain loop over the prints from the oldest on: each
//               pulls, none adds; the order holds across groups, and yet a pixel reads few of them; the recipe's spots first; only what faces a print; the
//               surface's own temperature where none reaches; the oldest are left out where the lines are short.
//   .Fade       the calculated share against numbers of a separate calculation in Python for five materials, three times of
//               touch and two touchers, and against the closed form for a thick slab without loss; one table for all that share it;
//               whole numbers for the strangest material.
//   .Blur       a spread outline keeps its warmth and spreads by as much as the heat does; a picture reads the mip that is blurred
//               as much, past the last one it grows and pales, and laid on by the texture layout it stops there.
//   .Strip      a strip lies from its older end to its newer, and its share goes from one to the other.
//   .Place      where a print lies and how it is turned, on a wall and a floor; it rides on what was touched; nothing there to
//               touch, and every value that makes no sense, is refused in words.
//   .Limits     240 with the spots, 32 that reach one place: the faintest goes, one line says so, and where that is the new one,
//               or nothing of it is left to see, the answer says so; round a pipe the place is on the pipe; a full recipe leaves no room.
//   .End        prints age on the thermal clock and go by themselves, their component too; a tag that comes or goes leaves them;
//               cleared by number, by actor, all; their picture is kept from garbage collection.
//   .Material   what was touched: named, the actor's own override, the library by the slot under the point, the tag, the
//               default with one Warning; an old library's type; both numbers set by hand; every preset says what it needs.
//   .Rpc        add_thermal_print and clear_thermal_prints: the answer, and each refusal with the param it names.
// The rows and the metadata of a sensor that draws prints: Thermal.Use.Rows. The shader's numbers: Thermal.Use.ShaderNumbers.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.Print; Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalUseComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Materials/Material.h"
#include "StaticMeshResources.h"
#include "Thermal/MaterialThermalLibrary.h"
#include "Thermal/ThermalPictures.h"
#include "Thermal/ThermalPrint.h"
#include "Thermal/ThermalUse.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace
{
    constexpr EAutomationTestFlags PrintTestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using namespace RS::Thermal::Use;
    using namespace RS::Thermal::Print;

    const FTouched Drywall{ 0.17, 750.0, 1000.0, 12.5 }, Wood{ 0.16, 600.0, 1700.0, 20.0 }, Slab{ 1.4, 2200.0, 900.0, 100.0 },
        Pane{ 1.0, 2500.0, 840.0, 4.0 }, Sheet{ 50.0, 7850.0, 470.0, 1.0 };

    double PrintSmooth(double t) { t = FMath::Clamp(t, 0.0, 1.0); return t * t * (3.0 - 2.0 * t); }

    /** Lines as the values picture holds them, at numbers that do not lie side by side, read as the shader reads them. */
    struct FPrintLines
    {
        TArray<int32> Numbers;
        TArray<RS::Thermal::Branch::FLine> Lines;
        FPrintLines(TConstArrayView<FDrawnSpot> Spots, const FVector& Origin, const int32 Num)
        {
            for (int32 i = 0; i < Num; ++i) { Numbers.Add(4095 - (i * 37) % 200); }
            Lines = PackHeatLines(Spots, Origin, Numbers);
        }
        float At(const FVector& World, const float Own_C, const FVector& Normal = FVector::UpVector,
                 TFunctionRef<float(int32, FVector2f, float)> Picture = [](int32, FVector2f, float) { return 1.0f; }, const float Pixel_cm = 0.0f, const bool bGiven = false) const
        {
            FSurfacePoint Point;
            Point.WorldPos = FVector3f(World);
            Point.Normal = FVector3f(Normal);
            Point.Pixel_cm = Pixel_cm;
            Point.Own_C = Own_C;
            Point.bGiven = bGiven;
            return HeatAt_C([this](int32 Number) -> const RS::Thermal::Branch::FLine& { return Lines[Numbers.IndexOfByKey(Number)]; }, Numbers[0], Point, Picture);
        }
    };

    FDrawnSpot FlatPrint(const FVector& At, const FVector& Half, const float Share, const float Touch_C, const float Edge_cm = 0.01f)
    {
        FDrawnSpot Out;
        Out.bPrint = true;
        Out.Shape = EThermalUseShape::Box;
        Out.World = FTransform(At);
        Out.HalfExtent_cm = Half;
        Out.Share = Out.OldShare = Share;
        Out.Touch_C = Touch_C;
        Out.SoftEdge = Edge_cm;
        return Out;
    }

    /** A print's weight at a point by its own words: a box, or a round patch, on what faces up. */
    double WeightOf(const FDrawnSpot& P, const FVector& World)
    {
        const FVector q = P.World.InverseTransformPosition(World) / P.HalfExtent_cm;
        const double Depth = PrintSmooth((1.0 - FMath::Abs(q.Z)) / 0.5);
        if (P.Shape == EThermalUseShape::Cylinder) { return P.Share * PrintSmooth((1.0 - FMath::Sqrt(q.X * q.X + q.Y * q.Y)) / P.SoftEdge) * Depth; }
        return P.Share * PrintSmooth((1.0 - FMath::Abs(q.X)) * P.HalfExtent_cm.X / P.SoftEdge) * PrintSmooth((1.0 - FMath::Abs(q.Y)) * P.HalfExtent_cm.Y / P.SoftEdge) * Depth;
    }

    UStaticMeshComponent* AddTouchable(AActor* Owner, const FVector& Size, const FVector& At = FVector::ZeroVector)
    {
        UStaticMeshComponent* Mesh = NewObject<UStaticMeshComponent>(Owner);
        Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
        if (!Owner->GetRootComponent()) { Owner->SetRootComponent(Mesh); }
        else { Mesh->SetupAttachment(Owner->GetRootComponent()); }
        Mesh->SetWorldTransform(FTransform(FQuat::Identity, At, Size / 100.0));
        Owner->AddInstanceComponent(Mesh);
        Mesh->RegisterComponent();
        return Mesh;
    }

    UThermalUseComponent* HolderOf(const AActor* Actor)
    {
        UThermalUseComponent* Use = Actor->FindComponentByClass<UThermalUseComponent>();
        return Use && IsValid(Use) && !Use->IsBeingDestroyed() ? Use : nullptr;
    }

    /** The prints an actor's next picture draws, the oldest first. */
    TArray<FDrawnSpot> PrintsOf(const AActor* Actor)
    {
        UThermalUseComponent* const Use = HolderOf(Actor);
        TArray<FDrawnSpot> Out = Use ? Use->DrawnSpots([](FName) { return INDEX_NONE; }) : TArray<FDrawnSpot>();
        Out.RemoveAll([](const FDrawnSpot& S) { return !S.bPrint; });
        return Out;
    }

    /** A world with a wall that faces +X at X = 0. */
    struct FWallFixture
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Thermal = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
        AActor* Wall = Fx.World->SpawnActor<AActor>();
        UStaticMeshComponent* Mesh = AddTouchable(Wall, FVector(20, 400, 300), FVector(-10, 0, 150));
        FThermalPrintResult Last;
        FString Error;

        /** A touch of the wall that names what it is made of. */
        static FThermalPrint Touch(const FVector& At = FVector(0, 0, 150))
        {
            FThermalPrint P;
            P.Position = At;
            P.Normal = FVector::ForwardVector;
            P.Material = FName("Plaster");
            return P;
        }
        bool Add(const FThermalPrint& P, AActor* To = nullptr) { return Thermal->AddThermalPrint(To ? To : Wall, P, Last, Error); }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalPrintPullTest, "RealisticSensors.Thermal.Print.Pull", PrintTestFlags)
bool FRSThermalPrintPullTest::RunTest(const FString& Parameters)
{
    const FVector Origin(1000, 2000, 50), Half(10, 10, 5);
    constexpr float Own = 20.0f, Hand = 33.0f, Can = 5.0f;
    auto Near = [this](const FString& What, float Got, double Want, double Tolerance = 1e-3)
    {
        return TestTrue(FString::Printf(TEXT("%s (%.4f, want %.4f)"), *What, Got, Want), FMath::IsNearlyEqual(static_cast<double>(Got), Want, Tolerance));
    };
    const FDrawnSpot Warm = FlatPrint(Origin, Half, 0.5f, Hand), Cold = FlatPrint(Origin, Half, 0.5f, Can);
    Near(TEXT("a print pulls halfway"), FPrintLines({ Warm }, Origin, 1).At(Origin, Own), 26.5);
    Near(TEXT("two pull further, and not past the hand"), FPrintLines({ Warm, Warm }, Origin, 1).At(Origin, Own), 29.75);
    Near(TEXT("a can after the hand"), FPrintLines({ Warm, Cold }, Origin, 1).At(Origin, Own), 15.75);
    Near(TEXT("a hand after the can"), FPrintLines({ Cold, Warm }, Origin, 1).At(Origin, Own), 22.75);
    TestEqual(TEXT("beside it the surface keeps its own to the bit"), FPrintLines({ Warm, Cold }, Origin, 1).At(Origin + FVector(10.5, 0, 0), 19.123456f), 19.123456f);
    TestEqual(TEXT("what faces away is not touched"), FPrintLines({ Warm }, Origin, 1).At(Origin, Own, FVector::DownVector), Own);
    {
        FDrawnSpot Ball = Warm;
        Ball.Shape = EThermalUseShape::Ellipsoid;
        Ball.SoftEdge = 0.5f;
        Near(TEXT("...but by a ball it is"), FPrintLines({ Ball }, Origin, 1).At(Origin, Own, FVector::DownVector), 26.5);
    }

    // The recipe's spots first, whatever place they have in the list; the warmest of them; then the prints.
    FDrawnSpot Lamp;
    Lamp.World = FTransform(Origin);
    Lamp.HalfExtent_cm = FVector(20);
    Lamp.SoftEdge = 0.5f;
    Lamp.Rise_C = 10.0f;
    TArray<FDrawnSpot> Mixed = { Warm };
    for (int32 i = 0; i < 30; ++i) { Mixed.Add(Lamp); Mixed.Last().Rise_C = 10.0f - 0.1f * i; }
    Mixed.Add(Cold);
    const FPrintLines Beside(Mixed, Origin, 3);
    Near(TEXT("on a warm spot a print pulls at the warmed surface"), Beside.At(Origin, Own), ((20.0 + 10.0) + 0.5 * (33.0 - 30.0)) * 0.5 + 0.5 * 5.0);
    Near(TEXT("...and beside the prints the spot is as it was"), Beside.At(Origin + FVector(0, 0, 9), Own), 30.0);
    auto Given = [&](const FVector& At) { return Beside.At(At, Own, FVector::UpVector, [](int32, FVector2f, float) { return 1.0f; }, 0.0f, true); };
    Near(TEXT("a surface whose temperature is given takes the prints alone"), Given(Origin), 15.75);
    TestEqual(TEXT("...and beside them keeps it to the bit"), Given(Origin + FVector(0, 0, 9)), Own);

    // 240 on one place, in ten lines: the order is what counts.
    FRandomStream Random(7);
    TArray<FDrawnSpot> Many;
    for (int32 i = 0; i < MaxSpots; ++i) { Many.Add(FlatPrint(Origin + 3.0 * Random.GetUnitVector() * FVector(1, 1, 0), Half, Random.FRandRange(0.01f, 0.3f), Random.FRandRange(0.0f, 40.0f))); }
    auto Loop = [&](const FVector& At)
    {
        double T = Own;
        for (const FDrawnSpot& P : Many) { T += WeightOf(P, At) * (P.Touch_C - T); }
        return T;
    };
    {
        const FPrintLines Lines(Many, Origin, 10);
        Near(TEXT("240 on one place, one after the other"), Lines.At(Origin, Own), Loop(Origin), 5e-3);
        // Where the lines are short the oldest are left out: they are the faintest, and the last word is the newest one's.
        const FPrintLines Short(Many, Origin, 5);
        double T = Own;
        for (int32 i = 120; i < 240; ++i) { T += WeightOf(Many[i], Origin) * (Many[i].Touch_C - T); }
        Near(TEXT("five lines hold the newest 120"), Short.At(Origin, Own), T, 5e-3);
    }

    // 240 scattered, boxes and round ones: the same at every point, though a pixel reads only some of the lines.
    Many.Reset();
    for (int32 i = 0; i < MaxSpots; ++i)
    {
        FDrawnSpot P = FlatPrint(Origin + FVector(Random.FRandRange(-100.0f, 100.0f), Random.FRandRange(-100.0f, 100.0f), 0), FVector(Random.FRandRange(8.0f, 20.0f), Random.FRandRange(8.0f, 20.0f), 5),
            Random.FRandRange(0.05f, 0.8f), Random.FRandRange(0.0f, 40.0f), Random.FRandRange(1.0f, 8.0f));
        P.World.SetRotation(FQuat(FVector::UpVector, Random.FRandRange(-3.0f, 3.0f)));
        if (i % 2 == 1) { P.Shape = EThermalUseShape::Cylinder; P.SoftEdge = 0.4f; }
        Many.Add(P);
    }
    const FPrintLines Lines(Many, Origin, 10);
    double Worst = 0.0;
    int32 Reached = 0;
    for (int32 i = 0; i < 5000; ++i)
    {
        const FVector At = Origin + FVector(Random.FRandRange(-120.0f, 120.0f), Random.FRandRange(-120.0f, 120.0f), Random.FRandRange(-4.0f, 4.0f));
        const double Want = Loop(At);
        Reached += Want != Own;
        Worst = FMath::Max(Worst, FMath::Abs(Lines.At(At, Own) - Want));
    }
    TestTrue(FString::Printf(TEXT("240 scattered at 5000 points, %d of them reached: at most %.5f C off"), Reached, Worst), Reached > 3000 && Worst < 0.01);

    // Hands scattered over a wall, their order at random: groups by age alone would all lie all over it.
    Many.Reset();
    for (int32 i = 0; i < MaxSpots; ++i) { Many.Add(FlatPrint(Origin + FVector(Random.FRandRange(-300.0f, 300.0f), Random.FRandRange(-170.0f, 170.0f), 0), Half, 0.5f, 33.0f)); }
    const FPrintLines Wall(Many, Origin, 10);
    int32 Read = 0;
    for (int32 i = 0; i < 1000; ++i)
    {
        const FVector3f At(Random.FRandRange(-300.0f, 300.0f), Random.FRandRange(-170.0f, 170.0f), 0.0f);
        for (int32 g = 0; g < 10; ++g)
        {
            const float* const Ball = &Wall.Lines[0].V[(GroupTexel + 2 * g) * 4];
            Read += FVector3f::Dist(At, FVector3f(Ball[0], Ball[1], Ball[2])) < Ball[3];
        }
    }
    TestTrue(FString::Printf(TEXT("a pixel of the wall reads %.1f of ten groups"), Read / 1000.0), Read < 3000);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalPrintFadeTest, "RealisticSensors.Thermal.Print.Fade", PrintTestFlags)
bool FRSThermalPrintFadeTest::RunTest(const FString& Parameters)
{
    // The shares 0.5, 2, 10, 30, 120 and 600 s after a touch of 1, 5 and 60 s by skin, from an own calculation in Python (another
    // grid, 1500 cells of one body with no far face for the wall's and the hand's ends alike; steps of 1/200 of the time).
    struct FCase { const TCHAR* Name; FTouched Touched; double Shares[3][6]; };
    const FCase Cases[] = {
        { TEXT("drywall"),  Drywall, { { .4547, .2845, .1308, .0693, .0276, .0085 }, { .6031, .4680, .2666, .1518, .0627, .0195 }, { .7065, .6487, .5208, .3876, .2086, .0715 } } },
        { TEXT("wood"),     Wood,    { { .4424, .2777, .1288, .0691, .0280, .0080 }, { .5867, .4566, .2622, .1510, .0634, .0182 }, { .6873, .6328, .5113, .3838, .2059, .0672 } } },
        { TEXT("concrete"), Slab,    { { .2500, .1600, .0783, .0451, .0215, .0084 }, { .3314, .2623, .1579, .0972, .0478, .0189 }, { .3881, .3627, .3047, .2415, .1483, .0649 } } },
        { TEXT("glass"),    Pane,    { { .2705, .1730, .0916, .0804, .0650, .0209 }, { .3588, .2852, .1971, .1801, .1456, .0469 }, { .5661, .5525, .5290, .5033, .4068, .1310 } } },
        { TEXT("1 mm steel"), Sheet, { { .2752, .2730, .2614, .2345, .1440, .0108 }, { .4736, .4697, .4498, .4036, .2479, .0186 }, { .7484, .7424, .7109, .6378, .3918, .0294 } } } };
    const double Touches[3] = { 1.0, 5.0, 60.0 }, Times[6] = { 0.5, 2.0, 10.0, 30.0, 120.0, 600.0 };
    for (const FCase& C : Cases)
    {
        double Worst = 0.0, WorstOf = 0.0;   // of 1; of the share itself
        for (int32 d = 0; d < 3; ++d)
        {
            const TSharedRef<const FFade> Fade = FFade::Shared(C.Touched, EThermalToucher::Skin, Touches[d]);
            for (int32 t = 0; t < 6; ++t)
            {
                const double Off = FMath::Abs(Fade->ShareAt(Times[t]) - C.Shares[d][t]);
                Worst = FMath::Max(Worst, Off);
                WorstOf = FMath::Max(WorstOf, Off / C.Shares[d][t]);
            }
        }
        TestTrue(FString::Printf(TEXT("%s: at most %.4f off, and %.1f %% of the share"), C.Name, Worst, 100.0 * WorstOf), Worst < 0.005 && WorstOf < (C.Touched == Sheet ? 0.15 : 0.03));   // a thin sheet ends as a plain exponential, where the steps are coarse
    }

    // A thick slab that loses nothing to the air: w(t) = E_t / (E_t + E_s) x (2/pi) x asin(sqrt(t_c / (t_c + t))).
    auto Effusivity = [](const FTouched& T) { return FMath::Sqrt(T.Conductivity_W_per_mK * T.Density_kg_per_m3 * T.SpecificHeat_J_per_kgK); };
    const FTouched Skin = ToucherOf(EThermalToucher::Skin);
    for (FTouched Thick : { Drywall, Slab, Sheet })
    {
        Thick.Thickness_mm = 1000.0 * 40.0 * FMath::Sqrt(Thick.Diffusivity_m2_per_s() * 100.0);
        const FFade Fade(Thick, Skin, 5.0, 0.0);
        double Worst = 0.0;
        for (const double t : { 0.3, 1.0, 3.0, 10.0, 30.0, 100.0 })
        {
            const double Want = Effusivity(Skin) / (Effusivity(Skin) + Effusivity(Thick)) * 2.0 / UE_DOUBLE_PI * FMath::Asin(FMath::Sqrt(5.0 / (5.0 + t)));
            Worst = FMath::Max(Worst, FMath::Abs(Fade.ShareAt(t) - Want));
        }
        TestTrue(FString::Printf(TEXT("thick, without loss, k = %g: at most %.4f off the closed form"), Thick.Conductivity_W_per_mK, Worst), Worst < 0.01);
    }

    const TSharedRef<const FFade> Wall = FFade::Shared(Drywall, EThermalToucher::Skin, 5.0);
    TestTrue(TEXT("one table for all that share it"), &Wall.Get() == &FFade::Shared(Drywall, EThermalToucher::Skin, 5.0).Get()
        && &Wall.Get() != &FFade::Shared(Drywall, EThermalToucher::Skin, 6.0).Get() && &Wall.Get() != &FFade::Shared(Drywall, EThermalToucher::Can, 5.0).Get());
    TestTrue(FString::Printf(TEXT("a can gives more than skin (%.3f, %.3f)"), FFade::Shared(Drywall, EThermalToucher::Can, 5.0)->ShareAt(0.0), Wall->ShareAt(0.0)),
        FFade::Shared(Drywall, EThermalToucher::Can, 5.0)->ShareAt(0.0) > Wall->ShareAt(0.0) + 0.03);
    TestTrue(FString::Printf(TEXT("half is left when it says so (%.2f s)"), Wall->HalfLeft_s()), FMath::IsNearlyEqual(Wall->ShareAt(Wall->HalfLeft_s()), 0.5 * Wall->ShareAt(0.0), 1e-3));
    double Before = 1.0;
    bool bFalls = true;
    for (double t = 0.0; t < 1e5; t = 1.3 * t + 0.01) { bFalls &= Wall->ShareAt(t) <= Before; Before = Wall->ShareAt(t); }
    TestTrue(TEXT("it falls all the way, to nothing"), bFalls && Before == 0.0);

    // The strangest material a tag can hold: numbers all the same.
    int32 Bad = 0;
    for (int32 i = 0; i < 243; ++i)
    {
        const double Some[3] = { 1e-38, 1.0, 3e38 };
        const FFade Odd({ Some[i % 3], Some[i / 3 % 3], Some[i / 9 % 3], Some[i / 27 % 3] }, Skin, Some[i / 81]);
        for (const double t : { 0.0, 0.005, 1.0, 1e9, 1e300 }) { const double S = Odd.ShareAt(t); Bad += !(S >= 0.0 && S <= 1.0); }
        Bad += !(Odd.ShareAt(0.0) > 0.0) || !(Odd.HalfLeft_s() > 0.0) || !FMath::IsFinite(Odd.HalfLeft_s());
    }
    TestEqual(TEXT("a share and a half time for every material"), Bad, 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalPrintBlurTest, "RealisticSensors.Thermal.Print.Blur", PrintTestFlags)
bool FRSThermalPrintBlurTest::RunTest(const FString& Parameters)
{
    // A shape as it is drawn once heat has spread it by Sigma_cm: its warmth, how wide it lies along x, and its middle.
    struct FLook { double Warmth = 0.0, Var_cm2 = 0.0, Middle = 0.0; };
    auto Look = [](EThermalUseShape Shape, const FVector& Half, double SoftEdge, double Sigma_cm)
    {
        const FSpread S = Spread(Shape, EThermalPictureLay::Flat, Half, SoftEdge, Sigma_cm);
        FDrawnSpot P = FlatPrint(FVector::ZeroVector, S.HalfExtent_cm, static_cast<float>(S.Share), 1.0f, static_cast<float>(S.SoftEdge));
        P.Shape = Shape;
        const FPrintLines Lines({ P }, FVector::ZeroVector, 1);
        FLook Out;
        constexpr int32 Steps = 200;
        for (int32 y = 0; y < Steps; ++y)
        {
            for (int32 x = 0; x < Steps; ++x)
            {
                const FVector At((2.0 * (x + 0.5) / Steps - 1.0) * S.HalfExtent_cm.X, (2.0 * (y + 0.5) / Steps - 1.0) * S.HalfExtent_cm.Y, 0.0);
                const double w = Lines.At(At, 0.0f);
                Out.Warmth += w;
                Out.Var_cm2 += w * At.X * At.X;
            }
        }
        Out.Var_cm2 /= Out.Warmth;
        Out.Warmth *= 4.0 * S.HalfExtent_cm.X * S.HalfExtent_cm.Y / (Steps * Steps);
        Out.Middle = Lines.At(FVector::ZeroVector, 0.0f);
        return Out;
    };
    struct FShape { const TCHAR* Name; EThermalUseShape Shape; FVector Half; double WarmthWithin, SpreadWithin; };
    for (const FShape& S : { FShape{ TEXT("box"), EThermalUseShape::Box, FVector(8, 10, 5), 0.01, 0.05 }, { TEXT("narrow box"), EThermalUseShape::Box, FVector(30, 3, 5), 0.01, 0.05 },
             { TEXT("round"), EThermalUseShape::Cylinder, FVector(8, 8, 5), 0.02, 0.10 }, { TEXT("oval"), EThermalUseShape::Cylinder, FVector(12, 6, 5), 0.05, 0.25 } })
    {
        const FLook New = Look(S.Shape, S.Half, 0.2, 0.0);
        double LastMiddle = New.Middle;
        for (const double Sigma : { 0.3, 1.0, 3.0, 10.0, 30.0 })
        {
            const FLook Old = Look(S.Shape, S.Half, 0.2, Sigma);
            TestTrue(FString::Printf(TEXT("%s spread by %.1f cm keeps its warmth (%.1f of %.1f)"), S.Name, Sigma, Old.Warmth, New.Warmth), FMath::IsNearlyEqual(Old.Warmth / New.Warmth, 1.0, S.WarmthWithin));
            const double Want = New.Var_cm2 + Sigma * Sigma;
            TestTrue(FString::Printf(TEXT("...and lies as wide as heat makes it (%.1f cm2, want %.1f)"), Old.Var_cm2, Want), FMath::IsNearlyEqual(Old.Var_cm2 / Want, 1.0, S.SpreadWithin));
            TestTrue(TEXT("...and its middle only fades"), Old.Middle <= LastMiddle + 1e-6);
            LastMiddle = Old.Middle;
        }
        TestTrue(FString::Printf(TEXT("%s spread wide has lost its middle (%.3f)"), S.Name, LastMiddle), LastMiddle < 0.2);
    }

    // A picture: the mip whose texel is as wide as the blur, or the pixel's where that is the wider one.
    const FVector Hand(10, 10, 5);
    auto MipAt = [&](EThermalPictureLay Lay, double Sigma_cm, float Pixel_cm, FSpread* OutSpread = nullptr)
    {
        const FSpread S = Spread(EThermalUseShape::Picture, Lay, Hand, 0.2, Sigma_cm);
        if (OutSpread) { *OutSpread = S; }
        FDrawnSpot P = FlatPrint(FVector::ZeroVector, S.HalfExtent_cm, static_cast<float>(S.Share), 1.0f);
        P.Shape = EThermalUseShape::Picture;
        P.Tile = 0;
        P.SoftEdge = static_cast<float>(S.SoftEdge);
        P.Blur_cm = static_cast<float>(S.Blur_cm);
        float Read = -1.0f;
        FPrintLines({ P }, FVector::ZeroVector, 1).At(FVector(0.5, 0.5, 0), 0.0f, FVector::UpVector, [&Read](int32, FVector2f, float Mip) { Read = Mip; return 1.0f; }, Pixel_cm);
        return Read;
    };
    const double Texel_cm = 20.0 / RS::Thermal::Pictures::TileTexels;
    TestTrue(TEXT("a new picture seen from near is sharp"), MipAt(EThermalPictureLay::Flat, 0.0, 0.01f) == 0.0f);
    TestTrue(TEXT("spread by 4 / sqrt(3) texels it reads the mip of four"), FMath::IsNearlyEqual(MipAt(EThermalPictureLay::Flat, 4.0 / FMath::Sqrt(3.0) * Texel_cm, 0.01f), 2.0f, 0.01f));
    TestTrue(TEXT("...of the pixel's eight where that is the wider"), FMath::IsNearlyEqual(MipAt(EThermalPictureLay::Flat, 2.0 * Texel_cm, static_cast<float>(8.0 * Texel_cm)), 3.0f, 0.01f));
    FSpread Past;
    const float LastMip = static_cast<float>(RS::Thermal::Pictures::NumMips - 1);
    TestTrue(TEXT("up to the last mip it keeps its size"), MipAt(EThermalPictureLay::Flat, 1.2, 0.01f, &Past) < LastMip && Past.HalfExtent_cm.Equals(Hand) && Past.Share == 1.0);
    TestTrue(FString::Printf(TEXT("past it, it grows and pales by as much (%s, %.3f)"), *Past.HalfExtent_cm.ToString(), Past.Share), MipAt(EThermalPictureLay::Flat, 6.0, 0.01f, &Past) == LastMip
        && Past.HalfExtent_cm.X > 14.0 && FMath::IsNearlyEqual(Past.Share * Past.HalfExtent_cm.X * Past.HalfExtent_cm.Y, 100.0, 1e-6) && Past.HalfExtent_cm.Z == Hand.Z);
    // One that is not square: the texel along its longer side is as wide as the blur, and it spreads alike both ways past the last mip.
    for (const FVector& Foot : { FVector(5.5, 13, 5), FVector(13, 5.5, 5) })
    {
        FDrawnSpot P = FlatPrint(FVector::ZeroVector, Foot, 1.0f, 1.0f);
        P.Shape = EThermalUseShape::Picture;
        P.Tile = 0;
        P.Blur_cm = static_cast<float>(8.0 * 26.0 / RS::Thermal::Pictures::TileTexels);
        float Read = -1.0f;
        FPrintLines({ P }, FVector::ZeroVector, 1).At(FVector(0.5, 0.5, 0), 0.0f, FVector::UpVector, [&Read](int32, FVector2f, float Mip) { Read = Mip; return 1.0f; }, 0.01f);
        TestTrue(FString::Printf(TEXT("a foot blurred by 8 texels of its length reads the mip of 8 (%.3f)"), Read), FMath::IsNearlyEqual(Read, 3.0f, 0.01f));
        for (const double Sigma : { 0.5, 2.0, 5.0, 20.0 })
        {
            const FSpread S = Spread(EThermalUseShape::Picture, EThermalPictureLay::Flat, Foot, 0.2, Sigma);
            const double Longer2 = FMath::Square(FMath::Max(S.HalfExtent_cm.X, S.HalfExtent_cm.Y));
            for (const int32 Axis : { 0, 1 })
            {
                // Its own fifth, and the filter's: a third of the blur's square, or of the last texel's (a quarter of the longer half size).
                const double Got = 0.2 * FMath::Square(S.HalfExtent_cm[Axis]) + FMath::Min(Sigma * Sigma, Longer2 / 48.0), Want = 0.2 * FMath::Square(Foot[Axis]) + Sigma * Sigma;
                TestTrue(FString::Printf(TEXT("...and spreads by %.1f cm along side %d (%.2f cm2, want %.2f)"), Sigma, Axis, Got, Want), FMath::IsNearlyEqual(Got / Want, 1.0, 1e-6));
            }
            TestTrue(TEXT("...and keeps its warmth"), FMath::IsNearlyEqual(S.Share * S.HalfExtent_cm.X * S.HalfExtent_cm.Y, 5.5 * 13.0, 1e-6));
        }
    }
    Past = Spread(EThermalUseShape::Picture, EThermalPictureLay::ByTexture, Hand, 0.2, 6.0);
    TestTrue(TEXT("...but not one the texture layout holds"), Past.HalfExtent_cm.Equals(Hand) && Past.Share == 1.0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalPrintStripTest, "RealisticSensors.Thermal.Print.Strip", PrintTestFlags)
bool FRSThermalPrintStripTest::RunTest(const FString& Parameters)
{
    FWallFixture W;
    FThermalPrint P = FWallFixture::Touch(FVector(0, -100, 100));
    P.Shape = EThermalPrintShape::Strip;
    P.To = FVector(0, 60, 220);   // up along the wall, 200 cm
    P.HalfSize_cm = FVector(0, 5, 5);
    P.Between_s = 60.0f;
    if (!TestTrue(FString::Printf(TEXT("it is laid (%s)"), *W.Error), W.Add(P))) { return false; }
    const FDrawnSpot D = PrintsOf(W.Wall)[0];
    TestTrue(FString::Printf(TEXT("from end to end, its newer one at +X (%s, %s)"), *D.World.ToString(), *D.HalfExtent_cm.ToString()),
        D.World.GetLocation().Equals(FVector(0, -20, 160), 0.01) && D.World.TransformPosition(FVector(100, 0, 0)).Equals(P.To, 0.01)
        && D.World.GetUnitAxis(EAxis::Z).Equals(FVector::ForwardVector, 1e-4) && D.HalfExtent_cm.X > 100.0 && D.HalfExtent_cm.X < 103.0);
    const TSharedRef<const FFade> Fade = FFade::Shared({ 0.17, 750.0, 1000.0, 12.5 }, EThermalToucher::Skin, 5.0);
    TestTrue(FString::Printf(TEXT("its ends are 0 and 60 s old (%.4f, %.4f)"), D.Share, D.OldShare),
        FMath::IsNearlyEqual(D.Share / D.OldShare, static_cast<float>(Fade->ShareAt(0.0) / Fade->ShareAt(60.0)), 1e-3f));
    const FPrintLines Lines({ D }, FVector::ZeroVector, 1);
    auto Along = [&](double Part) { return Lines.At(FMath::Lerp(P.Position, P.To, Part), 0.0f, FVector::ForwardVector) / P.Touch_C; };
    TestTrue(FString::Printf(TEXT("the share goes from one to the other (%.3f, %.3f, %.3f, %.3f, %.3f)"), Along(0.1), Along(0.3), Along(0.5), Along(0.7), Along(0.9)),
        Along(0.1) < Along(0.3) && Along(0.3) < Along(0.5) && Along(0.5) < Along(0.7) && Along(0.7) < Along(0.9)
        && FMath::IsNearlyEqual(Along(0.5), 0.5f * (D.Share + D.OldShare), 1e-3f));
    TestFalse(TEXT("two ends on one point are no strip"), [&] { P.To = P.Position + FVector(30, 0, 0); return W.Add(P); }());
    TestTrue(TEXT("...and the reason names the end"), W.Last.Refused == FName("To") && W.Error.Contains(TEXT("two ends")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalPrintPlaceTest, "RealisticSensors.Thermal.Print.Place", PrintTestFlags)
bool FRSThermalPrintPlaceTest::RunTest(const FString& Parameters)
{
    FWallFixture W;
    // Seen from +X at the wall, up is up and right is -Y... of a left-handed world: the picture's X.
    if (!TestTrue(TEXT("a touch of the wall"), W.Add(FWallFixture::Touch()))) { return false; }
    TestTrue(TEXT("the answer"), W.Last.Id == 1 && W.Last.Component == W.Mesh->GetFName() && W.Error.IsEmpty() && W.Last.Refused.IsNone());
    FDrawnSpot D = PrintsOf(W.Wall)[0];
    TestTrue(FString::Printf(TEXT("out of the wall, its lower edge down (%s)"), *D.World.ToString()), D.World.GetUnitAxis(EAxis::Z).Equals(FVector::ForwardVector, 1e-4)
        && D.World.GetUnitAxis(EAxis::Y).Equals(FVector::DownVector, 1e-4) && D.World.GetLocation().Equals(FVector(0, 0, 150), 0.01));
    // Right of who looks along -X with Z up, left-handed: forward x up = -(Y)... the cross product says it: right = up x forward.
    const FVector Right = FVector::CrossProduct(FVector::UpVector, -FVector::ForwardVector);
    TestTrue(TEXT("its right is the looker's right"), D.World.GetUnitAxis(EAxis::X).Equals(Right, 1e-4));
    W.Thermal->ClearThermalPrints();
    FThermalPrint Turned = FWallFixture::Touch();
    Turned.Turn_deg = 90.0f;
    W.Add(Turned);
    TestTrue(TEXT("a quarter turn clockwise: its upper edge points right"), (-PrintsOf(W.Wall)[0].World.GetUnitAxis(EAxis::Y)).Equals(Right, 1e-4));
    W.Thermal->ClearThermalPrints();
    FThermalPrint OnTop = FWallFixture::Touch(FVector(-10, 0, 300));
    OnTop.Normal = FVector(0, 0, 3);   // any length
    TestTrue(TEXT("on top of it"), W.Add(OnTop));
    TestTrue(TEXT("there its upper edge points to +X"), (-PrintsOf(W.Wall)[0].World.GetUnitAxis(EAxis::Y)).Equals(FVector::ForwardVector, 1e-4));

    // It rides on what was touched, and not on the actor's root.
    AActor* Machine = W.Fx.World->SpawnActor<AActor>();
    AddTouchable(Machine, FVector(100), FVector(1000, 0, 0));
    UStaticMeshComponent* Arm = AddTouchable(Machine, FVector(40), FVector(1000, 200, 0));
    FThermalPrint OnArm = FWallFixture::Touch(FVector(1020, 200, 0));
    TestTrue(TEXT("the arm is touched"), W.Add(OnArm, Machine) && W.Last.Component == Arm->GetFName());
    Arm->SetWorldLocation(FVector(1000, 200, 500));
    TestTrue(TEXT("the print goes with it"), PrintsOf(Machine)[0].World.GetLocation().Equals(FVector(1020, 200, 500), 0.01));
    W.Thermal->ClearThermalPrints(Machine);
    OnArm.On = Arm->GetFName();
    OnArm.Position = FVector(0, -20, 5);   // along the arm's own axes, in cm whatever its scale
    OnArm.Normal = FVector(0, -1, 0);
    TestTrue(FString::Printf(TEXT("a place on the component itself (%s)"), *W.Error), W.Add(OnArm, Machine) && PrintsOf(Machine)[0].World.GetLocation().Equals(FVector(1000, 180, 505), 0.01));

    // Refused, in words, and nothing changes.
    const int32 Before = PrintsOf(W.Wall).Num();
    auto Refused = [&](const TCHAR* Setting, const TCHAR* Words, TFunctionRef<void(FThermalPrint&)> Change)
    {
        FThermalPrint P = FWallFixture::Touch();
        Change(P);
        TestFalse(FString::Printf(TEXT("refused: %s"), Words), W.Add(P));
        TestTrue(FString::Printf(TEXT("...by %s, in words: %s"), *W.Last.Refused.ToString(), *W.Error), W.Last.Refused == FName(Setting) && W.Error.Contains(Words) && W.Last.Id == 0);
    };
    const float Nan = FMath::Sqrt(-1.0f);
    Refused(TEXT("Position"), TEXT("nothing of"), [](FThermalPrint& P) { P.Position.X = 60.0; });
    Refused(TEXT("Position"), TEXT("not a finite number"), [&](FThermalPrint& P) { P.Position.X = Nan; });
    Refused(TEXT("Normal"), TEXT("which way"), [](FThermalPrint& P) { P.Normal = FVector::ZeroVector; });
    for (const double Long : { 1e-300, 1e-5, 1e5, 1e300 })
    {
        FThermalPrint P = FWallFixture::Touch();
        P.Normal = FVector(Long, 0, 0);
        TestTrue(FString::Printf(TEXT("a normal of length %g is one (%s)"), Long, *W.Error), W.Add(P) && PrintsOf(W.Wall).Last().World.GetUnitAxis(EAxis::Z).Equals(FVector::ForwardVector, 1e-4));
        W.Thermal->ClearThermalPrints(W.Wall, W.Last.Id);
    }
    Refused(TEXT("Position"), TEXT("nothing of"), [](FThermalPrint& P) { P.Position.X = 1e300; });
    Refused(TEXT("HalfSize_cm"), TEXT("from 0.01 to 100000 cm"), [](FThermalPrint& P) { P.HalfSize_cm.X = 1e-39; });
    Refused(TEXT("HalfSize_cm"), TEXT("from 0.01 to 100000 cm"), [](FThermalPrint& P) { P.HalfSize_cm.Y = 1e39; });
    Refused(TEXT("To"), TEXT("at most 200000 cm"), [](FThermalPrint& P) { P.Shape = EThermalPrintShape::Strip; P.To = FVector(0, 1e200, 150); });
    Refused(TEXT("On"), TEXT("no component, bone or socket"), [](FThermalPrint& P) { P.On = FName("NoSuchPart"); });
    Refused(TEXT("Touch_C"), TEXT("not a finite number"), [&](FThermalPrint& P) { P.Touch_C = Nan; });
    Refused(TEXT("Touch_C"), TEXT("absolute zero"), [](FThermalPrint& P) { P.Touch_C = -300.0f; });
    Refused(TEXT("Touched_s"), TEXT("above 0"), [](FThermalPrint& P) { P.Touched_s = 0.0f; });
    Refused(TEXT("Ago_s"), TEXT("0 or more"), [](FThermalPrint& P) { P.Ago_s = -1.0f; });
    Refused(TEXT("FirstShare"), TEXT("at most 1"), [](FThermalPrint& P) { P.FirstShare = 1.5f; });
    Refused(TEXT("HalfLeft_s"), TEXT("above 0"), [](FThermalPrint& P) { P.HalfLeft_s = -1.0f; });
    Refused(TEXT("HalfSize_cm"), TEXT("from 0.01 to 100000 cm"), [](FThermalPrint& P) { P.HalfSize_cm.Z = 0.0; });
    Refused(TEXT("Picture"), TEXT("needs a Picture"), [](FThermalPrint& P) { P.Shape = EThermalPrintShape::Picture; });
    Refused(TEXT("Material"), TEXT("neither a type"), [](FThermalPrint& P) { P.Material = FName("Unobtainium"); });
    Refused(TEXT("Material"), TEXT("neither a type"), [](FThermalPrint& P) { P.Material = FName("SkyLWIR"); });
    TestEqual(TEXT("none of them left anything"), PrintsOf(W.Wall).Num(), Before);
    TestFalse(TEXT("no actor"), W.Thermal->AddThermalPrint(nullptr, FWallFixture::Touch(), W.Last, W.Error));
    TestTrue(TEXT("...is said"), W.Last.Refused == FName("Actor") && W.Error.Contains(TEXT("no such actor")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalPrintLimitsTest, "RealisticSensors.Thermal.Print.Limits", PrintTestFlags)
bool FRSThermalPrintLimitsTest::RunTest(const FString& Parameters)
{
    TestTrue(TEXT("the room beside spots"), MaxPrintsBeside(0) == 240 && MaxPrintsBeside(1) == 216 && MaxPrintsBeside(24) == 216 && MaxPrintsBeside(25) == 192 && MaxPrintsBeside(240) == 0);
    FWallFixture W;
    AActor* Floor = W.Fx.World->SpawnActor<AActor>();
    AddTouchable(Floor, FVector(4000, 4000, 20), FVector(0, 0, -510));
    auto Step = [](int32 i)
    {
        FThermalPrint P = FWallFixture::Touch(FVector(-900 + 100 * (i % 20), -700 + 100 * (i / 20), -500));
        P.Normal = FVector::UpVector;
        P.HalfSize_cm = FVector(5, 10, 5);
        return P;
    };
    int32 First = 0;
    for (int32 i = 0; i < 240; ++i)
    {
        FThermalPrint P = Step(i);
        P.FirstShare = i == 100 ? 0.05f : 0.0f;   // the faintest, neither the first nor the last nor the oldest
        if (!W.Add(P, Floor)) { AddError(W.Error); return false; }
        if (i == 0) { First = W.Last.Id; }
    }
    TestEqual(TEXT("240"), HolderOf(Floor)->NumPrints(), 240);
    TestEqual(TEXT("...in ten lines"), HolderOf(Floor)->NumLines(), 10);
    AddExpectedMessage(TEXT("it holds 240 prints, the most it can beside its 0 warm spots; the faintest goes"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    for (int32 i = 240; i < 243; ++i) { W.Add(Step(i), Floor); }
    TestEqual(TEXT("three more, and it holds 240 still"), HolderOf(Floor)->NumPrints(), 240);
    TestTrue(TEXT("...each of them kept"), W.Last.bKept && W.Last.WhyNotKept.IsEmpty());
    FThermalPrint Fainter = Step(243);
    Fainter.FirstShare = 0.01f;
    TestTrue(TEXT("one that is fainter than all of them is not refused"), W.Add(Fainter, Floor));
    TestTrue(FString::Printf(TEXT("...and not kept, which is said (%s)"), *W.Last.WhyNotKept), !W.Last.bKept && W.Last.WhyNotKept.Contains(TEXT("it holds 240 prints")) && W.Last.WhyNotKept.Contains(TEXT("it is the faintest")));
    TestTrue(TEXT("...and no other went for it"), HolderOf(Floor)->NumPrints() == 240 && !PrintsOf(Floor).ContainsByPredicate([](const FDrawnSpot& S) { return S.Share < 0.02f; }));
    TestEqual(TEXT("the faintest went first"), W.Thermal->ClearThermalPrints(Floor, First + 100), 0);
    TestEqual(TEXT("...and not the first to come"), W.Thermal->ClearThermalPrints(Floor, First + 239), 1);

    // One place: 32 that reach the middle of the new one.
    AddExpectedMessage(TEXT("33 prints reach one place, and at most 32 may; the faintest goes"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    int32 Faint = 0;
    for (int32 i = 0; i < 40; ++i)
    {
        FThermalPrint P = FWallFixture::Touch();
        P.FirstShare = i == 20 ? 0.05f : 0.0f;
        W.Add(P);
        if (i == 20) { Faint = W.Last.Id; }
        FThermalPrint Beside = FWallFixture::Touch(FVector(0, 40, 150));   // near, and does not reach
        if (i % 4 == 0) { W.Add(Beside); }
    }
    TestEqual(TEXT("32 on the place and 10 beside it"), HolderOf(W.Wall)->NumPrints(), 42);
    FThermalPrint Weak = FWallFixture::Touch();
    Weak.FirstShare = 0.01f;
    W.Add(Weak);
    TestTrue(FString::Printf(TEXT("the faintest of all does not stay (%s)"), *W.Last.WhyNotKept), !W.Last.bKept && W.Last.WhyNotKept.Contains(TEXT("33 prints reach one place")) && HolderOf(W.Wall)->NumPrints() == 42);
    TestEqual(TEXT("the faintest went"), W.Thermal->ClearThermalPrints(W.Wall, Faint), 0);

    // One of which nothing is left to see: no error, and nothing stays of it.
    AActor* Bare = W.Fx.World->SpawnActor<AActor>();
    AddTouchable(Bare, FVector(100), FVector(5000, 0, 0));
    FThermalPrint Long = FWallFixture::Touch(FVector(5050, 0, 0));
    Long.Ago_s = 7200.0f;
    TestTrue(TEXT("two hours old"), W.Add(Long, Bare));
    TestTrue(FString::Printf(TEXT("...it is not kept (%s)"), *W.Last.WhyNotKept), !W.Last.bKept && W.Last.Id > 0 && W.Last.WhyNotKept.Contains(TEXT("nothing of it is left to see")) && !HolderOf(Bare));

    // Round a pipe along Z with a radius of 20: what is near on the pipe counts, not what lies on its other side.
    AActor* Pipe = W.Fx.World->SpawnActor<AActor>();
    AddTouchable(Pipe, FVector(40), FVector(6000, 0, 0));
    auto Round = [](const FVector& Out)
    {
        FThermalPrint P = FWallFixture::Touch(FVector(6000, 0, 0) + 20.0 * Out);
        P.Normal = Out;
        P.Shape = EThermalPrintShape::Picture;
        P.PictureLay = EThermalPictureLay::Wrapped;
        P.Picture = LoadObject<UTexture>(nullptr, TEXT("/Engine/EngineResources/WhiteSquareTexture"));
        P.HalfSize_cm = FVector(10, 10, 20);
        return P;
    };
    AddExpectedMessage(TEXT("33 prints reach one place, and at most 32 may; the faintest goes"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    for (int32 i = 0; i < 32; ++i)
    {
        W.Add(Round(FVector(1, 0, 0)), Pipe);
        W.Add(Round(FVector(-1, 0, 0)), Pipe);
    }
    TestEqual(TEXT("32 on each side"), HolderOf(Pipe)->NumPrints(), 64);
    FThermalPrint Flat = FWallFixture::Touch(FVector(6020, 0, 0));
    W.Add(Flat, Pipe);
    TestEqual(TEXT("one more, flat, on the one side: 32 there still"), HolderOf(Pipe)->NumPrints(), 64);

    // Beside a recipe's spots.
    AActor* Full = W.Fx.World->SpawnActor<AActor>();
    AddTouchable(Full, FVector(200), FVector(3000, 0, 0));
    UThermalUseComponent* Use = NewObject<UThermalUseComponent>(Full);
    Use->Recipe = NAME_None;
    Use->Spots.Init(FThermalUseSpot(), MaxSpots);
    Full->AddInstanceComponent(Use);
    Use->RegisterComponent();
    TestFalse(TEXT("240 spots leave no room"), W.Add(FWallFixture::Touch(FVector(3100, 0, 0)), Full));
    TestTrue(TEXT("...which is said"), W.Last.Refused == FName("Actor") && W.Error.Contains(TEXT("carries 240 warm spots")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalPrintEndTest, "RealisticSensors.Thermal.Print.End", PrintTestFlags)
bool FRSThermalPrintEndTest::RunTest(const FString& Parameters)
{
    FWallFixture W;
    W.Add(FWallFixture::Touch());
    FThermalPrint Old = FWallFixture::Touch(FVector(0, 100, 150));
    Old.Ago_s = 60.0f;
    Old.Touch_C = 34.0f;
    W.Add(Old);
    TArray<FDrawnSpot> Now = PrintsOf(W.Wall);
    if (!TestEqual(TEXT("two prints"), Now.Num(), 2)) { return false; }
    TestTrue(TEXT("the one that ended before comes first, whenever it was told"), Now[0].Touch_C == 34.0f && Now[0].Share < Now[1].Share);
    const float Before = Now[1].Share;
    W.Thermal->AdvanceSeconds(60.0, 10.0f);
    Now = PrintsOf(W.Wall);
    const TSharedRef<const FFade> Fade = FFade::Shared({ 0.17, 750.0, 1000.0, 12.5 }, EThermalToucher::Skin, 5.0);
    const FSpread Spreads = Spread(EThermalUseShape::Box, EThermalPictureLay::Flat, FVector(8, 10, 5), 0.2, 100.0 * FMath::Sqrt(2.0 * Drywall.Diffusivity_m2_per_s() * 60.0));
    TestTrue(FString::Printf(TEXT("a minute on the thermal clock fades it (%.4f to %.4f)"), Before, Now[1].Share), FMath::IsNearlyEqual(Now[1].Share, static_cast<float>(Fade->ShareAt(60.0) * Spreads.Share), 1e-4f));
    TestTrue(TEXT("...and widens it"), Now[1].HalfExtent_cm.Equals(Spreads.HalfExtent_cm, 1e-3) && Now[1].HalfExtent_cm.X > 8.5);
    TestTrue(TEXT("the holder was made for them"), HolderOf(W.Wall)->bMadeForPrints);
    W.Thermal->AdvanceSeconds(3600.0, 60.0f);
    TestTrue(TEXT("an hour later they are gone, and what held them"), !HolderOf(W.Wall) && W.Thermal->GetThermalUses().Num() == 0);

    // The tag: a car that is touched before it has one, and keeps its prints when it goes.
    AActor* Car = W.Fx.World->SpawnActor<AActor>();
    AddTouchable(Car, FVector(450, 180, 150), FVector(1000, 0, 75));
    FThermalPrint Door = FWallFixture::Touch(FVector(1000, 90, 75));
    Door.Normal = FVector(0, 1, 0);
    W.Add(Door, Car);
    Car->Tags = { FName("RS_ThermalUse=Car,speed=40") };
    TestTrue(TEXT("the tag is taken"), W.Thermal->RescanActorForThermalTags(Car));
    UThermalUseComponent* Use = HolderOf(Car);
    TestTrue(TEXT("one component holds both"), Use && Use->bMadeByTag && !Use->bMadeForPrints && Use->NumSpots() == 13 && Use->NumPrints() == 1 && Use->NumLines() == 2);
    W.Thermal->AdvanceSeconds(1.0, 1.0f);
    Car->Tags.Empty();
    W.Thermal->RescanActorForThermalTags(Car);
    TestTrue(TEXT("the tag gone, the print stays and the spots go"), HolderOf(Car) && Use->NumSpots() == 0 && Use->NumPrints() == 1 && Use->bMadeForPrints);
    Car->Tags = { FName("RS_ThermalUse=Car,speed=40") };
    W.Thermal->RescanActorForThermalTags(Car);
    W.Thermal->ClearThermalPrints(Car);
    TestTrue(TEXT("the prints gone, the spots stay"), HolderOf(Car) && Use->NumSpots() == 13 && Use->NumPrints() == 0);

    // Several that go at once, beside one that went without a word (its place in the list is taken out with the first of them).
    AActor* Gone = W.Fx.World->SpawnActor<AActor>();
    for (int32 i = 0; i < 2; ++i)
    {
        UThermalUseComponent* const Lost = NewObject<UThermalUseComponent>(Gone);
        W.Thermal->RegisterThermalUse(Lost);
        Lost->MarkAsGarbage();
    }
    TArray<AActor*> Touched;
    for (int32 i = 0; i < 3; ++i)
    {
        AActor* const Box = Touched.Add_GetRef(W.Fx.World->SpawnActor<AActor>());
        AddTouchable(Box, FVector(100), FVector(3000 + 300 * i, 0, 0));
        W.Add(FWallFixture::Touch(FVector(3050 + 300 * i, 0, 0)), Box);
    }
    W.Thermal->AdvanceSeconds(3600.0, 60.0f);
    TestFalse(TEXT("none of them is left"), Touched.ContainsByPredicate([](const AActor* Box) { return HolderOf(Box) != nullptr; }));

    // Taken away by hand.
    W.Add(FWallFixture::Touch());
    const int32 Id = W.Last.Id;
    W.Add(FWallFixture::Touch(FVector(0, 100, 150)));
    W.Add(Door, Car);
    TestEqual(TEXT("one by its number"), W.Thermal->ClearThermalPrints(nullptr, Id), 1);
    TestEqual(TEXT("...once"), W.Thermal->ClearThermalPrints(nullptr, Id), 0);
    TestEqual(TEXT("an actor's"), W.Thermal->ClearThermalPrints(W.Wall), 1);
    TestNull(TEXT("...and what held them"), HolderOf(W.Wall));
    TestEqual(TEXT("all"), W.Thermal->ClearThermalPrints(), 1);

    // A part that goes takes its prints with it.
    UStaticMeshComponent* Board = AddTouchable(W.Wall, FVector(10, 50, 50), FVector(100, 0, 150));
    TestTrue(TEXT("on the board"), W.Add(FWallFixture::Touch(FVector(105, 0, 150))) && W.Last.Component == Board->GetFName());
    Board->DestroyComponent();
    TestEqual(TEXT("it is not drawn"), PrintsOf(W.Wall).Num(), 0);
    W.Thermal->AdvanceSeconds(1.0, 1.0f);
    TestNull(TEXT("...and goes"), HolderOf(W.Wall));

    // Its picture.
    TWeakObjectPtr<UTexture2D> Picture = UTexture2D::CreateTransient(4, 4, PF_B8G8R8A8);
    FThermalPrint Hand = FWallFixture::Touch();
    Hand.Shape = EThermalPrintShape::Picture;
    Hand.Picture = Picture.Get();
    AddExpectedMessage(TEXT("is not ready"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
    TestTrue(FString::Printf(TEXT("a picture (%s)"), *W.Error), W.Add(Hand));
    Hand.Picture = nullptr;
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
    TArray<UTexture*> Held;
    HolderOf(W.Wall)->AddPictures(Held);
    TestTrue(TEXT("the print holds its picture"), Picture.IsValid() && Held.Num() == 1 && Held[0] == Picture.Get());
    W.Thermal->ClearThermalPrints();
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
    TestFalse(TEXT("...and no longer than it lives"), Picture.IsValid());
    Picture = UTexture2D::CreateTransient(4, 4, PF_B8G8R8A8);
    Hand.Picture = Picture.Get();
    W.Add(Hand);
    Hand.Picture = nullptr;
    Picture->MarkAsGarbage();   // as an editor deletes an asset by force
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
    const TArray<FDrawnSpot> Without = PrintsOf(W.Wall);
    TestTrue(TEXT("a picture deleted by force: the print has none"), !Picture.IsValid() && Without.Num() == 1 && !Without[0].Picture);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalPrintMaterialTest, "RealisticSensors.Thermal.Print.Material", PrintTestFlags)
bool FRSThermalPrintMaterialTest::RunTest(const FString& Parameters)
{
    FWallFixture W;
    auto Took = [&](const TCHAR* What, const TCHAR* Material, const TCHAR* From, const FThermalPrint& P, AActor* Actor = nullptr)
    {
        const bool bAdded = W.Add(P, Actor);
        TestTrue(FString::Printf(TEXT("%s: %s, %s%s"), What, *W.Last.Material, *W.Last.MaterialFrom, *W.Error), bAdded && W.Last.Material == Material && W.Last.MaterialFrom.Contains(From));
        return W.Last;
    };
    FThermalPrint Named = FWallFixture::Touch(), Bare = Named;
    Bare.Material = NAME_None;
    const FThermalPrintResult Plaster = Took(TEXT("named"), TEXT("Plaster"), TEXT("a preset"), Named);

    // Nobody says what it is.
    AddExpectedMessage(TEXT("no thermal type is known for its material"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    const FThermalPrintResult Assumed = Took(TEXT("nothing known"), TEXT("Concrete"), TEXT("assumed"), Bare);
    Took(TEXT("...said once"), TEXT("Concrete"), TEXT("assumed"), Bare);
    Named.Material = FName("Concrete");
    const FThermalPrintResult Concrete = Took(TEXT("the preset"), TEXT("Concrete"), TEXT("a preset"), Named);
    TestTrue(TEXT("the default is the preset Concrete"), Concrete.FirstShare == Assumed.FirstShare && Concrete.HalfLeft_s == Assumed.HalfLeft_s);
    TestTrue(FString::Printf(TEXT("plaster starts warmer (%.2f, %.2f)"), Plaster.FirstShare, Concrete.FirstShare), Plaster.FirstShare > Concrete.FirstShare + 0.1f);

    // The actor's tag.
    W.Wall->Tags = { FName("RS_Thermal=Wood") };
    Took(TEXT("the tag"), TEXT("RS_Thermal=Wood"), TEXT("slot"), Bare);
    W.Wall->Tags = { FName("RS_Thermal=eps=0.9") };
    Took(TEXT("a tag that does not say it"), TEXT("Concrete"), TEXT("assumed"), Bare);
    W.Wall->Tags = { FName("RS_Thermal=Wood,k=50,rho=7850,cp=500,thickness=1") };
    const FThermalPrintResult Metal = Took(TEXT("a tag's own numbers"), TEXT("RS_Thermal=Wood,k=50,rho=7850,cp=500,thickness=1"), TEXT("slot"), Bare);
    Named.Material = FName("SteelOxidized");
    W.Add(Named);
    TestEqual(TEXT("...are steel's"), Metal.HalfLeft_s, W.Last.HalfLeft_s);

    // Its label, when nothing else says it; a tag changes the label's material and does not hide it.
    const USensorWorldSubsystem* const Labels = W.Fx.World->GetSubsystem<USensorWorldSubsystem>();
    const USemanticPaletteAsset* const Palette = USensorWorldSubsystem::ResolveLabelPalette(W.Wall);
    const FSemanticClassEntry* const OfBrick = Palette ? Palette->Classes.FindByPredicate([](const FSemanticClassEntry& E) { return E.ThermalPreset == EThermalMaterialPreset::Brick; }) : nullptr;
    if (!TestTrue(TEXT("precondition: a class of brick"), Labels && OfBrick)) { return false; }
    const FString LabelTag = USensorWorldSubsystem::ResolveLabelTagPrefix(W.Wall) + OfBrick->ClassName, OfLabel = TEXT("the label ") + OfBrick->ClassName;
    Named.Material = FName("Brick");
    W.Add(Named);
    const float Brick = W.Last.HalfLeft_s;
    W.Wall->Tags = { FName(*LabelTag) };
    TestEqual(TEXT("a labelled wall fades as its label's type"), Took(TEXT("the label"), *OfLabel, TEXT("slot"), Bare).HalfLeft_s, Brick);
    W.Wall->Tags.Add(FName("RS_Thermal=eps=0.9"));
    TestEqual(TEXT("...with a tag that does not say it too"), Took(TEXT("a label and a tag"), *OfLabel, TEXT("slot"), Bare).HalfLeft_s, Brick);
    W.Wall->Tags[1] = FName("RS_Thermal=thickness=1");
    TestTrue(TEXT("...and one that says how thick it is changes that alone"), Took(TEXT("a label and a thickness"), TEXT("RS_Thermal=thickness=1"), TEXT("slot"), Bare).HalfLeft_s != Brick
        && FMath::IsNearlyEqual(W.Last.FirstShare, FFade({ 0.70, 2000.0, 840.0, 1.0 }, ToucherOf(EThermalToucher::Skin), 5.0).ShareAt(0.0), 1e-4));
    W.Wall->Tags.Empty();
    W.Mesh->ComponentTags = { FName(*LabelTag) };
    Took(TEXT("the mesh's own label"), *OfLabel, TEXT("slot"), Bare);
    W.Mesh->ComponentTags.Empty();

    // The sensor's library, by the slot under the point of a mesh of several. Each slot's own triangle: no trace of ours finds it.
    UMaterialThermalLibrary* Library = NewObject<UMaterialThermalLibrary>();
    UThermalSensor* Sensor = NewObject<UThermalSensor>(W.Fx.HostActor);
    Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Sensor->Config.MaterialLibrary = Library;
    W.Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    AActor* Model = W.Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* Mesh = NewObject<UStaticMeshComponent>(Model);
    UStaticMesh* const Asset = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/EngineMeshes/SM_MatPreviewMesh_01.SM_MatPreviewMesh_01"));
    if (!TestTrue(TEXT("precondition: a mesh of several slots"), Asset && Asset->GetStaticMaterials().Num() > 1)) { return false; }
    Mesh->SetStaticMesh(Asset);
    Model->SetRootComponent(Mesh);
    Model->AddInstanceComponent(Mesh);
    Mesh->SetWorldLocationAndRotation(FVector(0, 5000, 0), FRotator(0, 30, 0));
    Mesh->RegisterComponent();
    FMeshThermalBinding& OfMesh = Library->MeshBindings.AddDefaulted_GetRef();
    OfMesh.Mesh = Asset;
    for (int32 Slot = 0; Slot < Asset->GetStaticMaterials().Num(); ++Slot)
    {
        FMaterialTypeEntry& Type = Library->Types.AddDefaulted_GetRef();
        Type.TypeName = FName(*FString::Printf(TEXT("type_%d"), Slot));
        Type.Thermal = GetThermalPresetProperties(EThermalMaterialPreset::Glass);
        Type.Thermal.Thickness_mm = 1.0f + Slot;
        FMeshSlotBinding& Bind = OfMesh.Slots.AddDefaulted_GetRef();
        Bind.SlotIndex = Slot;
        Bind.TypeName = Type.TypeName;
    }
    const FStaticMeshLODResources& LOD = Asset->GetRenderData()->LODResources[0];
    TSet<int32> Seen;
    for (const FStaticMeshSection& Section : LOD.Sections)
    {
        FVector Middle, Normal;
        double Largest = 0.0;
        for (uint32 t = 0; t < Section.NumTriangles; ++t)
        {
            FVector V[3];
            for (int32 c = 0; c < 3; ++c) { V[c] = FVector(LOD.VertexBuffers.PositionVertexBuffer.VertexPosition(LOD.IndexBuffer.GetIndex(Section.FirstIndex + 3 * t + c))); }
            const FVector Cross = FVector::CrossProduct(V[2] - V[0], V[1] - V[0]);   // out of a front face of Unreal's
            if (Cross.Size() > Largest) { Largest = Cross.Size(); Normal = Cross / Largest; Middle = (V[0] + V[1] + V[2]) / 3.0; }
        }
        FThermalPrint P = Bare;
        P.Position = Mesh->GetComponentTransform().TransformPosition(Middle);
        P.Normal = Mesh->GetComponentTransform().TransformVectorNoScale(Normal);
        Took(*FString::Printf(TEXT("section of slot %d"), Section.MaterialIndex), *FString::Printf(TEXT("type_%d"), Section.MaterialIndex), TEXT("the slot at the point"), P, Model);
        Seen.Add(Section.MaterialIndex);
    }
    TestTrue(TEXT("more than one slot was met"), Seen.Num() > 1);
    Sensor->Config.ThermalTagPrefix = TEXT("MyHeat=");
    W.Wall->Tags = { FName("RS_Thermal=Wood"), FName("MyHeat=Glass") };
    Took(TEXT("the tag the sensor reads"), TEXT("MyHeat=Glass"), TEXT("slot"), Bare);

    // The library by the material, then what goes before it: the actor's own override, and the caller's word.
    UMaterial* Paint = NewObject<UMaterial>();
    W.Mesh->SetMaterial(0, Paint);
    W.Wall->Tags.Empty();
    FMaterialBinding& ByMaterial = Library->MaterialBindings.AddDefaulted_GetRef();
    ByMaterial.Material = Paint;
    ByMaterial.TypeName = FName("type_1");
    Took(TEXT("the library's binding of the material"), TEXT("type_1"), TEXT("only slot"), Bare);
    UThermalObjectComponent* Object = NewObject<UThermalObjectComponent>(W.Wall);
    Object->SlotOverrides.AddDefaulted_GetRef().TypeName = FName("type_0");
    W.Wall->AddInstanceComponent(Object);
    Object->RegisterComponent();
    Took(TEXT("the actor's own override"), TEXT("type_0"), TEXT("only slot"), Bare);
    UThermalObjectComponent* Second = NewObject<UThermalObjectComponent>(W.Wall);
    Second->SlotOverrides.AddDefaulted_GetRef().TypeName = FName("type_1");
    W.Wall->AddInstanceComponent(Second);
    Second->RegisterComponent();
    const UThermalObjectComponent* const Read = UThermalSensor::FindTemperatureOwningComponent(W.Wall);
    Took(TEXT("of two the one the sensor reads"), *Read->SlotOverrides[0].TypeName.ToString(), TEXT("only slot"), Bare);
    Read == Second ? Second->SlotOverrides.Reset() : Object->SlotOverrides.Reset();
    Took(TEXT("...and never the other"), TEXT("type_1"), TEXT("only slot"), Bare);
    Second->SlotOverrides.Reset();
    Object->SlotOverrides.Reset();
    Named.Material = FName("type_1");
    Took(TEXT("named, a type"), TEXT("type_1"), TEXT("a type of the sensor's library"), Named);

    // A type saved before there was a thickness: its preset's four values, not the struct's own three.
    FMaterialTypeEntry Saved;
    Saved.ThermalPreset = EThermalMaterialPreset::Rubber;
    const FTouched FromPreset = TouchedOf(Saved);
    TestTrue(TEXT("an old type of a preset"), FromPreset.Thickness_mm == 10.0 && FromPreset.Density_kg_per_m3 == 1150.0);
    Saved.ThermalPreset = EThermalMaterialPreset::Custom;
    Saved.Thermal.Conductivity_W_per_mK = 0.05f;
    TestTrue(TEXT("an old one of its own: its three, as thick as the default"), FMath::IsNearlyEqual(TouchedOf(Saved).Conductivity_W_per_mK, 0.05, 1e-6) && TouchedOf(Saved).Thickness_mm == 100.0);

    // Set by hand.
    FThermalPrint Hand = FWallFixture::Touch(FVector(0, 100, 150));
    Hand.FirstShare = 0.8f;
    Hand.HalfLeft_s = 100.0f;
    W.Add(Hand);
    TestTrue(TEXT("by hand: the answer says it"), W.Last.FirstShare == 0.8f && W.Last.HalfLeft_s == 100.0f);
    AActor* Other = W.Fx.World->SpawnActor<AActor>();
    AddTouchable(Other, FVector(20, 4000, 4000), FVector(990, 0, 0));
    Hand.Position = FVector(1000, 0, 0);
    Hand.HalfSize_cm = FVector(200, 200, 5);   // so large that its middle does not spread away
    W.Add(Hand, Other);
    TestTrue(TEXT("...and it starts there"), FMath::IsNearlyEqual(PrintsOf(Other)[0].Share, 0.8f, 1e-5f));
    W.Thermal->AdvanceSeconds(100.0, 10.0f);
    TestTrue(FString::Printf(TEXT("...and half is left then (%.4f)"), PrintsOf(Other)[0].Share), FMath::IsNearlyEqual(PrintsOf(Other)[0].Share, 0.4f, 0.002f));

    // Every preset a surface can have says all four.
    const UEnum* const Presets = StaticEnum<EThermalMaterialPreset>();
    for (int32 i = 0; i < Presets->NumEnums() - 1; ++i)
    {
        const EThermalMaterialPreset Preset = static_cast<EThermalMaterialPreset>(Presets->GetValueByIndex(i));
        if (Preset == EThermalMaterialPreset::Custom || Preset == EThermalMaterialPreset::SkyLWIR) { continue; }
        FTouched T;
        TestTrue(FString::Printf(TEXT("preset %s says what a touch needs"), *Presets->GetNameStringByIndex(i)), TouchedOf(GetThermalPresetProperties(Preset), T));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalPrintRpcTest, "RealisticSensors.Thermal.Print.Rpc", PrintTestFlags)
bool FRSThermalPrintRpcTest::RunTest(const FString& Parameters)
{
    FWallFixture W;
    USensorApiSubsystem* Api = W.Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!TestNotNull(TEXT("the API"), Api)) { return false; }
    W.Wall->Tags = { FName("RS_Name:PrintRpcWall") };
    auto Call = [Api](const TCHAR* Method, const FString& Params)
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "%s", "params": %s})"), Method, *Params));
    };
    auto Result = [](const RealisticSensorsTests::FRpcReply& R)
    {
        const TSharedPtr<FJsonObject>* Object = nullptr;
        return R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Object) ? *Object : MakeShared<FJsonObject>().ToSharedPtr();
    };
    auto Number = [](const TSharedPtr<FJsonObject>& O, const TCHAR* Key) { double V = -999.0; O->TryGetNumberField(Key, V); return V; };

    TSharedPtr<FJsonObject> R = Result(Call(TEXT("add_thermal_print"), TEXT(R"({"actor": "printrpcwall", "position": [0, 0, 150], "normal": [1, 0, 0], "material": "Plaster"})")));
    TestTrue(TEXT("a hand with nothing but its place"), Number(R, TEXT("id")) == 1.0 && Number(R, TEXT("first_share")) > 0.5 && Number(R, TEXT("half_left_s")) > 1.0
        && R->GetStringField(TEXT("actor")) == W.Wall->GetName() && R->GetStringField(TEXT("component")) == W.Mesh->GetName()
        && R->GetStringField(TEXT("material")) == TEXT("Plaster") && !R->GetStringField(TEXT("material_from")).IsEmpty() && R->GetBoolField(TEXT("kept")) && !R->HasField(TEXT("why_not_kept")));
    R = Result(Call(TEXT("add_thermal_print"), TEXT(R"({"actor": "PrintRpcWall", "position": [0, -50, 100], "normal": [1, 0, 0], "shape": "Strip", "to": [0, 50, 100], "between_s": 30, "half_size_cm": [1, 4, 6],
        "touch_c": 4, "touched_s": 2, "toucher": "CAN", "ago_s": 3, "material": "Glass", "first_share": 0.5, "half_left_s": 40, "soft_edge": 0.5})")));
    TestTrue(TEXT("a can drawn along it, all by hand"), Number(R, TEXT("id")) == 2.0 && Number(R, TEXT("first_share")) == 0.5 && Number(R, TEXT("half_left_s")) == 40.0);
    TArray<FDrawnSpot> Now = PrintsOf(W.Wall);
    if (!TestEqual(TEXT("both are there"), Now.Num(), 2)) { return false; }
    TestTrue(TEXT("...as they were told"), Now[0].Touch_C == 4.0f && Now[0].OldShare < Now[0].Share && Now[0].Share < 0.5f && Now[0].HalfExtent_cm.Z == 6.0 && Now[1].Touch_C == 33.0f);
    R = Result(Call(TEXT("add_thermal_print"), TEXT(R"({"actor": "PrintRpcWall", "position": [0, 0, 150], "normal": [1, 0, 0], "shape": "cylinder", "turn_deg": 90, "half_size_cm": [3, 9, 5], "material": "Plaster"})")));
    Now = PrintsOf(W.Wall);
    TestTrue(TEXT("a round one, turned"), Now.Num() == 3 && Now[2].Shape == EThermalUseShape::Cylinder && FMath::Abs(Now[2].World.GetUnitAxis(EAxis::X).Z) > 0.999);
    R = Result(Call(TEXT("add_thermal_print"), FString::Printf(TEXT(R"({"actor": "PrintRpcWall", "on": "%s", "position": [10, 0, 0], "normal": [1, 0, 0], "shape": "picture", "picture": "/Engine/EngineResources/WhiteSquareTexture",
        "picture_lay": "by_texture", "layout_from": [0.25, 0], "layout_to": [0.5, 0.75], "material": "Plaster"})"), *W.Mesh->GetName())));
    Now = PrintsOf(W.Wall);
    TestTrue(TEXT("a picture, on the component, by the texture layout"), Now.Num() == 4 && Now[3].Shape == EThermalUseShape::Picture && Now[3].Lay == EThermalPictureLay::ByTexture
        && Now[3].LayoutFrom == FVector2D(0.25, 0) && Now[3].LayoutTo == FVector2D(0.5, 0.75) && Now[3].Picture && Now[3].World.GetLocation().Equals(FVector(0, 0, 150), 0.01));

    auto Refused = [&](const TCHAR* Field, const TCHAR* Reason, const TCHAR* Words, const TCHAR* More)
    {
        const RealisticSensorsTests::FRpcReply Reply = Call(TEXT("add_thermal_print"), FString::Printf(TEXT(R"({"actor": "PrintRpcWall", "normal": [1, 0, 0], %s})"), More));
        TestTrue(FString::Printf(TEXT("refused (%s, %s): %s"), *Reply.ErrorDataString(TEXT("field")), *Reply.ErrorDataString(TEXT("reason")), *Reply.ErrorMessage()),
            Reply.ErrorDataString(TEXT("field")) == Field && Reply.ErrorDataString(TEXT("reason")) == Reason && Reply.ErrorMessage().Contains(Words));
    };
    Refused(TEXT("position"), TEXT("param_invalid"), TEXT("nothing of"), TEXT(R"("position": [90, 0, 150])"));
    Refused(TEXT("material"), TEXT("param_invalid"), TEXT("neither a type"), TEXT(R"("position": [0, 0, 150], "material": "Unobtainium")"));
    Refused(TEXT("on"), TEXT("param_invalid"), TEXT("no component, bone or socket"), TEXT(R"("position": [0, 0, 150], "on": "NoSuchPart")"));
    Refused(TEXT("to"), TEXT("param_missing"), TEXT("newer end"), TEXT(R"("position": [0, 0, 150], "shape": "strip")"));
    Refused(TEXT("picture"), TEXT("param_invalid"), TEXT("there is no texture"), TEXT(R"("position": [0, 0, 150], "shape": "picture", "picture": "/Game/NoSuchTexture")"));
    Refused(TEXT("touch_c"), TEXT("param_invalid"), TEXT("not finite as a float"), TEXT(R"("position": [0, 0, 150], "touch_c": 1e39)"));
    TestTrue(TEXT("a name nobody has"), Call(TEXT("add_thermal_print"), TEXT(R"({"actor": "PrintRpcNobody", "position": [0, 0, 0], "normal": [1, 0, 0]})")).ErrorDataString(TEXT("reason")) == TEXT("actor_not_found"));
    TestTrue(TEXT("...nor to clear"), Call(TEXT("clear_thermal_prints"), TEXT(R"({"actor": "PrintRpcNobody"})")).ErrorDataString(TEXT("reason")) == TEXT("actor_not_found"));

    R = Result(Call(TEXT("add_thermal_print"), TEXT(R"({"actor": "PrintRpcWall", "position": [0, 0, 150], "normal": [1, 0, 0], "ago_s": 1e6, "material": "Plaster"})")));
    TestTrue(TEXT("one long gone: no error, not kept, and why"), R->HasField(TEXT("kept")) && !R->GetBoolField(TEXT("kept")) && R->GetStringField(TEXT("why_not_kept")).Contains(TEXT("left to see")));
    for (const TCHAR* Id : { TEXT("2147483648"), TEXT("4294967298"), TEXT("1e300"), TEXT("0"), TEXT("1.5") })
    {
        const RealisticSensorsTests::FRpcReply Reply = Call(TEXT("clear_thermal_prints"), FString::Printf(TEXT(R"({"id": %s})"), Id));
        TestTrue(FString::Printf(TEXT("the number %s clears nothing (%s)"), Id, *Reply.ErrorMessage()), Reply.ErrorDataString(TEXT("reason")) == TEXT("param_invalid") && Reply.ErrorDataString(TEXT("field")) == TEXT("id"));
    }
    if (!TestEqual(TEXT("...all four are there"), PrintsOf(W.Wall).Num(), 4)) { return false; }

    TestEqual(TEXT("one goes"), Number(Result(Call(TEXT("clear_thermal_prints"), TEXT(R"({"actor": "PrintRpcWall", "id": 2})"))), TEXT("removed")), 1.0);
    TestEqual(TEXT("the others go"), Number(Result(Call(TEXT("clear_thermal_prints"), TEXT("{}"))), TEXT("removed")), 3.0);
    TestEqual(TEXT("none is left"), PrintsOf(W.Wall).Num(), 0);
    TestTrue(TEXT("a touched wall is no object in use"), Call(TEXT("set_thermal_use"), TEXT(R"({"actor": "PrintRpcWall"})")).ErrorMessage().Contains(TEXT("carries no heat from use")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
