// ThermalUseTests.cpp — heat from use (RS ADR-0061; Thermal/ThermalUse.h, UThermalUseComponent, set_thermal_use).
//
//   .Curve        the settled rise at the three speeds, between them and beyond.
//   .TimeLaw      a settled start stays; one long step gives what many small ones give, whatever the constants are to one
//                 another (equal, a lag of 0, a warm lag unlike the cool one and the target crossed on the way); the step
//                 agrees with a plain integration; a car that stops has a bonnet that warms for minutes and then cools,
//                 a tyre that fades at its constant, and is as unused after a day.
//   .Tag          the whole grammar; one bad part refuses the tag, with the reason.
//   .Places       a preset on a box: every spot on the vehicle, the front turned by front=, a wheel the model names taken
//                 over the proportions, the 24 spots of a heat line never passed.
//   .HeatLine     the packed line, read as the shader reads it, against each shape worked out by itself: the largest rise
//                 of the spots at a point, never their sum; a spot for one column alone; the bore of a tyre; the limit.
//   .Groups       240 spots in ten lines that do not lie side by side: at every point the heat is the one of a plain loop over
//                 all of them; every group's ball holds its spots; 24 spots stay one group in their own order.
//   .Picture      a picture as a shape: which way it lies, that only what faces it is warm and only as deep as it reaches,
//                 the mip a far pixel reads, no tile no spot.
//   .Tiles        the picture sheet's book: a texture keeps its tile, a 65th in one capture gets none, a tile is free when
//                 its texture has gone, else the one asked for longest ago goes; what is no 2D texture is refused.
//   .Sheet        on a real card alone: what is drawn into the sheet stays there through the clear a new render target gets
//                 at the next scene render; a render target is read at its full size, never by its stale mips; no texture is
//                 held once the last sensor that draws pictures has stopped.
//   .ShaderNumbers  the numbers ThermalSide.ush states again are the C++ ones.
//   .TableRoom    no value set's line and no library type reaches what heat takes, and a heat line is no value set's.
//   .Rows         a sensor's rows with an object in use beside one that is not: only the first's key changes, a mesh it
//                 gains joins, an object no longer in use reads as before; with more objects than lines the farthest is drawn
//                 unused, and takes a slot only when it is a tenth nearer; an object that gains spots gains lines and keeps
//                 its first; one is drawn whole or not at all; what a frame's metadata names: no picture that is missing, no
//                 2D texture, the sheet itself or not ready yet (one Warning each, the last after many captures), and nothing
//                 once the mode is stencil.
//   .Component    the tag makes, starts over, leaves alone and removes the component; RS_Thermal= and RS_ThermalUse= do
//                 not read each other; the thermal clock moves the spots, a solve does not; the measured speed, a jump
//                 left out; the stage clear takes it.
//   .FirstState   what the first picture shows: a car that moves is as driven, the thermal clock standing, and not where a
//                 speed or a parking time was given; a change before the first picture starts from the state before it.
//   .Parts        a wheel that is gone takes its spots with it until it is back; a car without a size is looked at once; a
//                 hand-made list that changes keeps the state of each name that stays.
//   .LateActors   an actor spawned while the world plays, and one of a streamed level, are read for every thermal tag,
//                 once, and a component that is there already is left alone.
//   .Rpc          set_thermal_use reads, sets, returns to the measured speed, parks, and refuses.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.Use; Quit"

#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"
#include "../TestRenderNotingThermalSensor.h"
#include "../TestRpcHelpers.h"
#include "../TestSwitchedMaterial.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalOccluderComponent.h"
#include "Control/ThermalUseComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Dom/JsonObject.h"
#include "Algo/Count.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Thermal/ThermalPictures.h"
#include "Thermal/ThermalUse.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using namespace RS::Thermal::Use;
    namespace Branch = RS::Thermal::Branch;

    const FBox CarBox(FVector(-225.0, -90.0, 0.0), FVector(225.0, 90.0, 150.0));

    TArray<FThermalUseSpot> CarSpots()
    {
        TArray<FString> Wheels;
        return PlacePreset(EThermalUsePreset::Car, CarBox, EThermalUseFront::PlusX, {}, Wheels);
    }

    const FThermalUseSpot* Named(const TArray<FThermalUseSpot>& Spots, const TCHAR* Name)
    {
        return Spots.FindByPredicate([Name](const FThermalUseSpot& S) { return S.Name == FName(Name); });
    }

    /** A cube of the engine's, scaled to a size in cm, on an actor. */
    UStaticMeshComponent* AddBlock(AActor* Owner, const FVector& Size, UMaterialInterface* Material = nullptr)
    {
        UStaticMeshComponent* Mesh = NewObject<UStaticMeshComponent>(Owner);
        Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
        Mesh->SetWorldScale3D(Size / 100.0);
        if (Material) { Mesh->SetMaterial(0, Material); }
        if (!Owner->GetRootComponent()) { Owner->SetRootComponent(Mesh); }
        Owner->AddInstanceComponent(Mesh);
        Mesh->RegisterComponent();
        return Mesh;
    }

    float RiseOf(UThermalUseComponent* Use, const TCHAR* Name)
    {
        for (const FThermalUseReading& R : Use->GetSpotRises()) { if (R.Name == FName(Name)) { return R.Rise_C; } }
        return -1.0f;
    }

    UThermalUseComponent* LiveUse(const AActor* Actor)
    {
        UThermalUseComponent* Use = Actor->FindComponentByClass<UThermalUseComponent>();
        return Use && IsValid(Use) && !Use->IsBeingDestroyed() ? Use : nullptr;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseCurveTest, "RealisticSensors.Thermal.Use.Curve", TestFlags)
bool FRSThermalUseCurveTest::RunTest(const FString& Parameters)
{
    FThermalUseSpot Spot;
    Spot.RiseStanding_C = 24.0f;
    Spot.RiseTown_C = 10.0f;
    Spot.RiseMotorway_C = 6.0f;
    TestEqual(TEXT("standing"), CurveRise_C(Spot, 0.0f), 24.0f);
    TestEqual(TEXT("below 0 is standing"), CurveRise_C(Spot, -5.0f), 24.0f);
    TestEqual(TEXT("half way to town"), CurveRise_C(Spot, 20.0f), 17.0f);
    TestEqual(TEXT("town"), CurveRise_C(Spot, 40.0f), 10.0f);
    TestEqual(TEXT("half way to the motorway"), CurveRise_C(Spot, 75.0f), 8.0f);
    TestEqual(TEXT("motorway"), CurveRise_C(Spot, 110.0f), 6.0f);
    TestEqual(TEXT("held beyond"), CurveRise_C(Spot, 300.0f), 6.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseTimeLawTest, "RealisticSensors.Thermal.Use.TimeLaw", TestFlags)
bool FRSThermalUseTimeLawTest::RunTest(const FString& Parameters)
{
    const FDrive Town{ true, 40.0f, 1.0f }, Off{ false, 0.0f, 1.0f };
    const TArray<FThermalUseSpot> Car = CarSpots();
    for (const FThermalUseSpot& Spot : Car)
    {
        const FState Start = Settled(Spot, Town);
        TestTrue(FString::Printf(TEXT("%s: a settled start stays"), *Spot.Name.ToString()),
            FMath::IsNearlyEqual(Step(Spot, Start, Town, 5000.0).Rise_C, Start.Rise_C, 1e-9));
        TestTrue(FString::Printf(TEXT("%s: as unused after a day"), *Spot.Name.ToString()), Step(Spot, Start, Off, 86400.0).Rise_C < 1e-3);
    }

    // Pairs of constants of every kind: a spot of each, driven through a warming and a cooling stretch from a state that is
    // no settled one, in one step, in 997 steps, and by a plain integration of the two equations.
    struct FCase { const TCHAR* What; float Warm, Cool, Up, Down; bool bEngine; };
    const FCase Cases[] = {
        { TEXT("the bonnet's"), 600, 3600, 120, 120, true }, { TEXT("the tyre's"), 0, 0, 360, 1200, false },
        { TEXT("no surface lag"), 240, 480, 0, 0, true },    { TEXT("equal constants"), 300, 300, 300, 300, true },
        { TEXT("nearly equal"), 300, 300, 300.01f, 299.99f, true }, { TEXT("a slow surface, quick to cool"), 60, 90, 900, 30, true },
        { TEXT("an engine at once"), 0, 0, 200, 50, true },  { TEXT("quick up, slow down"), 500, 100, 20, 700, true } };
    for (const FCase& C : Cases)
    {
        FThermalUseSpot Spot;
        Spot.RiseStanding_C = 24.0f; Spot.RiseTown_C = 10.0f; Spot.RiseMotorway_C = 6.0f;
        Spot.EngineWarm_s = C.Warm; Spot.EngineCool_s = C.Cool; Spot.LagUp_s = C.Up; Spot.LagDown_s = C.Down; Spot.bNeedsEngine = C.bEngine;
        for (const FDrive& Drive : { Off, FDrive{ true, 0.0f, 1.0f }, FDrive{ true, 110.0f, 0.5f } })
        {
            for (const FState From : { FState{ C.bEngine ? 0.8 : 1.0, 3.0 }, FState{ C.bEngine ? 0.2 : 1.0, 12.0 }, FState{ C.bEngine ? 0.0 : 1.0, 0.0 } })
            {
                for (const double Span : { 30.0, 400.0, 3600.0 })
                {
                    const FState One = Step(Spot, From, Drive, Span);
                    FState Many = From;
                    for (int32 i = 0; i < 997; ++i) { Many = Step(Spot, Many, Drive, Span / 997.0); }
                    double S = From.Warmth, R = From.Rise_C;
                    const double End = !C.bEngine || Drive.bEngineOn ? 1.0 : 0.0, Tau = C.bEngine ? (Drive.bEngineOn ? C.Warm : C.Cool) : 0.0;
                    const double Curve = CurveRise_C(Spot, Drive.Speed_kmh) * Drive.RiseScale, h = Span / 200000.0;
                    for (int32 i = 0; i < 200000; ++i)
                    {
                        const double SBefore = S;
                        S = Tau > 0.0 ? S + (End - S) * h / Tau : End;
                        const double Goal = Curve * 0.5 * (SBefore + S), Lag = Goal > R ? C.Up : C.Down;
                        R = Lag > 0.0 ? R + (Goal - R) * h / Lag : Curve * S;
                    }
                    const FString What = FString::Printf(TEXT("%s, %s at %g km/h, from (%.1f, %g), %g s"), C.What, Drive.bEngineOn ? TEXT("on") : TEXT("off"),
                        Drive.Speed_kmh, From.Warmth, From.Rise_C, Span);
                    TestTrue(FString::Printf(TEXT("%s: one step %.9f, many %.9f"), *What, One.Rise_C, Many.Rise_C),
                        FMath::IsNearlyEqual(One.Rise_C, Many.Rise_C, 1e-6) && FMath::IsNearlyEqual(One.Warmth, Many.Warmth, 1e-9));
                    TestTrue(FString::Printf(TEXT("%s: one step %.5f, integrated %.5f"), *What, One.Rise_C, R), FMath::IsNearlyEqual(One.Rise_C, R, 5e-3));
                }
            }
        }
    }

    // A car that stops.
    const FThermalUseSpot& Bonnet = *Named(Car, TEXT("bonnet_rear"));
    const double Driving = Settled(Bonnet, Town).Rise_C;
    double Peak = Driving;
    int32 PeakAt = 0;
    for (int32 Minute = 1; Minute <= 180; ++Minute)
    {
        const double Rise = ParkedSince(Bonnet, 1.0f, Minute).Rise_C;
        if (Rise > Peak) { Peak = Rise; PeakAt = Minute; }
    }
    TestTrue(FString::Printf(TEXT("the bonnet warms after the stop: %.1f to %.1f C at %d min"), Driving, Peak, PeakAt),
        Peak > 1.5 * Driving && PeakAt >= 3 && PeakAt <= 15);
    TestTrue(TEXT("...and is below its start hours later"), ParkedSince(Bonnet, 1.0f, 180.0).Rise_C < Driving);
    const FThermalUseSpot& Tyre = *Named(Car, TEXT("tyre_front_left"));
    TestTrue(TEXT("a tyre fades at its constant"), FMath::IsNearlyEqual(ParkedSince(Tyre, 1.0f, 20.0).Rise_C, 12.0 / UE_DOUBLE_EULERS_NUMBER, 1e-4));
    TestEqual(TEXT("a step of no time changes nothing"), Step(Tyre, FState{ 1.0, 5.0 }, Town, 0.0).Rise_C, 5.0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseTagTest, "RealisticSensors.Thermal.Use.Tag", TestFlags)
bool FRSThermalUseTagTest::RunTest(const FString& Parameters)
{
    FUseTag Tag;
    FString Error;
    TestTrue(TEXT("the preset alone"), ParseTag(TEXT("Car"), Tag, Error));
    TestTrue(TEXT("...engine on, measured speed, not parked"), Tag.Preset == EThermalUsePreset::Car && Tag.bEngineOn && Tag.Speed_kmh < 0.0f
        && Tag.Parked_min < 0.0f && Tag.Rise == 1.0f && Tag.Front == EThermalUseFront::PlusX);
    TestTrue(TEXT("every key"), ParseTag(TEXT("electriccar, engine=OFF, speed=0, rise=0.5, front=-Y"), Tag, Error));
    TestTrue(TEXT("...as given"), Tag.Preset == EThermalUsePreset::ElectricCar && !Tag.bEngineOn && Tag.Speed_kmh == 0.0f && Tag.Rise == 0.5f
        && Tag.Front == EThermalUseFront::MinusY);
    TestTrue(TEXT("parked"), ParseTag(TEXT("Car,parked=5"), Tag, Error) && !Tag.bEngineOn && Tag.Parked_min == 5.0f);

    const FUseTag Before = Tag;
    for (const TCHAR* Bad : { TEXT(""), TEXT("Lorry"), TEXT("Custom"), TEXT("Car,"), TEXT("Car,fast"), TEXT("Car,speed="), TEXT("Car,speed=fast"),
        TEXT("Car,speed=-4"), TEXT("Car,speed=1e39"), TEXT("Car,engine=yes"), TEXT("Car,front=x+"), TEXT("Car,speed=40,colour=red"),
        TEXT("Car,speed=40,speed=50"), TEXT("Car,parked=5,engine=on"), TEXT("Car,parked=5,speed=40") })
    {
        Error.Reset();
        TestFalse(FString::Printf(TEXT("'%s' is refused"), Bad), ParseTag(Bad, Tag, Error));
        TestFalse(FString::Printf(TEXT("'%s': with a reason"), Bad), Error.IsEmpty());
    }
    TestTrue(TEXT("a refused tag writes nothing"), Tag.Parked_min == Before.Parked_min && Tag.Speed_kmh == Before.Speed_kmh);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUsePlacesTest, "RealisticSensors.Thermal.Use.Places", TestFlags)
bool FRSThermalUsePlacesTest::RunTest(const FString& Parameters)
{
    TArray<FString> Wheels;
    const TArray<FThermalUseSpot> Car = PlacePreset(EThermalUsePreset::Car, CarBox, EThermalUseFront::PlusX, {}, Wheels);
    TestEqual(TEXT("bonnet, its rear, grille, exhaust, underbody, four tyres, four wheel centres"), Car.Num(), 13);
    TestEqual(TEXT("each wheel's way is told"), Wheels.Num(), 4);
    for (const FThermalUseSpot& Spot : Car)
    {
        TestTrue(FString::Printf(TEXT("%s lies on the car"), *Spot.Name.ToString()), CarBox.IsInsideOrOn(Spot.Local.GetLocation()));
    }
    auto At = [&](const TArray<FThermalUseSpot>& Spots, const TCHAR* Name) { return Named(Spots, Name)->Local.GetLocation(); };
    TestTrue(TEXT("the grille leads, then the bonnet, then its rear, the exhaust last"), At(Car, TEXT("grille")).X > At(Car, TEXT("bonnet")).X
        && At(Car, TEXT("bonnet")).X > At(Car, TEXT("bonnet_rear")).X && At(Car, TEXT("exhaust_tip")).X < -200.0);
    TestTrue(TEXT("left is left"), At(Car, TEXT("tyre_front_left")).Y < 0.0 && At(Car, TEXT("tyre_rear_right")).Y > 0.0);
    TestTrue(TEXT("a wheel's axle lies across the car"), FMath::Abs(Named(Car, TEXT("tyre_front_left"))->Local.GetUnitAxis(EAxis::Z).Y) > 0.999);

    // The same car modelled along -Y: each spot is the first car's, turned.
    const FQuat Turn = FrontRotation(EThermalUseFront::MinusY);
    const TArray<FThermalUseSpot> Turned = PlacePreset(EThermalUsePreset::Car, CarBox.TransformBy(FTransform(Turn)), EThermalUseFront::MinusY, {}, Wheels);
    for (int32 i = 0; i < Car.Num() && i < Turned.Num(); ++i)
    {
        TestTrue(FString::Printf(TEXT("%s turns with the front"), *Car[i].Name.ToString()),
            Turned[i].Local.GetLocation().Equals(Turn.RotateVector(Car[i].Local.GetLocation()), 0.01)
            && Turned[i].HalfExtent_cm.Equals(Car[i].HalfExtent_cm, 0.01));
    }

    // Wheels the model names: a component with bounds, a bone without; its nut, the four in one mesh and a double are not taken.
    const FWheelPart Parts[] = {
        { FName("WheelFL"), TEXT("component"), FVector(150, -70, 35), FVector(35, 12, 35) },
        { FName("WheelNut"), TEXT("component"), FVector(150, 70, 35), FVector(2, 2, 2) },
        { FName("Wheels"), TEXT("component"), FVector(0, 0, 35), FVector(190, 90, 35) },
        { FName("wheel_fl"), TEXT("bone"), FVector(152, -72, 36), FVector::ZeroVector },
        { FName("wheel_rr"), TEXT("bone"), FVector(-140, 72, 30), FVector::ZeroVector } };
    const TArray<FThermalUseSpot> Real = PlacePreset(EThermalUsePreset::ElectricCar, CarBox, EThermalUseFront::PlusX, Parts, Wheels);
    TestEqual(TEXT("an electric car: a bonnet and eight on its wheels"), Real.Num(), 9);
    TestEqual(TEXT("the component is ridden"), Named(Real, TEXT("tyre_front_left"))->RidesOn, FName("WheelFL"));
    TestTrue(TEXT("...at its place"), At(Real, TEXT("tyre_front_left")).Equals(FVector(150, -70, 35), 0.01));
    TestEqual(TEXT("the bone is ridden"), Named(Real, TEXT("wheel_rear_right"))->RidesOn, FName("wheel_rr"));
    TestTrue(TEXT("the others go by the proportions"), Named(Real, TEXT("tyre_front_right"))->RidesOn.IsNone()
        && Wheels.ContainsByPredicate([](const FString& S) { return S.StartsWith(TEXT("front_right: by the proportions")); }));

    TestTrue(TEXT("names that say wheel"), IsWheelName(TEXT("VisWheel_FR")) && IsWheelName(TEXT("tyre01")) && IsWheelName(TEXT("Tire")));
    TestFalse(TEXT("names that only hold it"), IsWheelName(TEXT("SteeringWheel")) || IsWheelName(TEXT("WheelArch_L")) || IsWheelName(TEXT("Body")));

    TArray<FWheelPart> Many;   // a road train
    for (int32 i = 0; i < 20; ++i) { Many.Add({ FName("wheel", i + 1), TEXT("bone"), FVector(-900 + 200 * (i / 2), i % 2 ? 100 : -100, 40), FVector::ZeroVector }); }
    TestTrue(TEXT("never more spots than a heat line holds"),
        PlacePreset(EThermalUsePreset::Car, FBox(FVector(-1000, -125, 0), FVector(1000, 125, 380)), EThermalUseFront::PlusX, Many, Wheels).Num() <= MaxSpotsPerLine);
    TestEqual(TEXT("no box, no spots"), PlacePreset(EThermalUsePreset::Car, FBox(ForceInit), EThermalUseFront::PlusX, {}, Wheels).Num(), 0);
    return true;
}

namespace
{
    /** An object's lines as the values picture holds them, read as the shader reads them. */
    struct FHeatLines
    {
        TArray<int32> Numbers;
        TArray<Branch::FLine> Lines;
        FHeatLines(TConstArrayView<FDrawnSpot> Spots, const FVector& Origin, TConstArrayView<int32> InNumbers = { 4095 })
            : Numbers(InNumbers), Lines(PackHeatLines(Spots, Origin, InNumbers)) {}

        float At(const FSurfacePoint& Point, TFunctionRef<float(int32, FVector2f, float)> Picture = [](int32, FVector2f, float) { return 1.0f; }) const
        {
            return HeatAt_C([this](int32 Number) -> const Branch::FLine& { return Lines[Numbers.IndexOfByKey(Number)]; }, Numbers[0], Point, Picture);
        }
        float At(const FVector& World, int32 Column = 0) const { return At(FSurfacePoint{ FVector3f(World), FVector3f::UpVector, 0.0f, Column }); }
    };

    /** A shape by its own words, from its transform and not from the packed rows. */
    double Alone_C(const FDrawnSpot& S, const FVector& World)
    {
        const FVector q = S.World.InverseTransformPosition(World) / S.HalfExtent_cm;
        auto Smooth = [](double t) { t = FMath::Clamp(t, 0.0, 1.0); return t * t * (3.0 - 2.0 * t); };
        const double Across = FMath::Sqrt(q.X * q.X + q.Y * q.Y);
        const double d = S.Shape == EThermalUseShape::Ellipsoid ? q.Size() : S.Shape == EThermalUseShape::Box ? q.GetAbsMax() : FMath::Max(Across, FMath::Abs(q.Z));
        return S.Rise_C * Smooth((1.0 - d) / S.SoftEdge) * (S.Hollow > 0.0f ? Smooth((Across - S.Hollow) / S.SoftEdge) : 1.0);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseHeatLineTest, "RealisticSensors.Thermal.Use.HeatLine", TestFlags)
bool FRSThermalUseHeatLineTest::RunTest(const FString& Parameters)
{
    // Three shapes that overlap, turned and far from the world's origin.
    const FVector Origin(120000.0, -80000.0, 500.0);
    TArray<FDrawnSpot> Spots;
    auto Add = [&](EThermalUseShape Shape, const FVector& Off, const FRotator& Rot, const FVector& Half, float Soft, float Hollow, float Rise, int32 Column)
    {
        Spots.Add(FDrawnSpot{ FTransform(Rot, Origin + Off), Half, Shape, Soft, Hollow, Rise, Column, nullptr, INDEX_NONE });
    };
    Add(EThermalUseShape::Ellipsoid, FVector(20, 0, 0), FRotator(10, 30, 5), FVector(60, 30, 40), 0.8f, 0.0f, 24.0f, INDEX_NONE);
    Add(EThermalUseShape::Box, FVector(0, 10, 5), FRotator(0, 45, 0), FVector(50, 50, 20), 0.3f, 0.0f, 12.0f, INDEX_NONE);
    Add(EThermalUseShape::Cylinder, FVector(-30, 0, 0), FRotator(90, 0, 0), FVector(35, 35, 12), 0.1f, 0.6f, 22.0f, INDEX_NONE);
    Add(EThermalUseShape::Box, FVector(0, 0, 0), FRotator(0, 0, 0), FVector(80, 80, 80), 0.1f, 0.0f, 50.0f, 7);
    const FHeatLines Line(Spots, Origin);
    TestEqual(TEXT("the count leads"), Line.Lines[0].V[0], 4.0f);

    FRandomStream Random(61);
    int32 Warm = 0, Overlaps = 0;
    double Worst = 0.0;
    for (int32 i = 0; i < 20000; ++i)
    {
        // The shader's own input: a world position in floats (steps of 0.008 cm out here).
        const FVector P(FVector3f(Origin + FVector(Random.FRandRange(-90, 90), Random.FRandRange(-90, 90), Random.FRandRange(-60, 60))));
        for (const int32 Column : { 0, 7 })
        {
            double Want = 0.0, Sum = 0.0;
            for (const FDrawnSpot& S : Spots)
            {
                if (S.OnlyColumn != INDEX_NONE && S.OnlyColumn != Column) { continue; }
                Want = FMath::Max(Want, Alone_C(S, P));
                Sum += Alone_C(S, P);
            }
            const double Got = Line.At(P, Column);
            Worst = FMath::Max(Worst, FMath::Abs(Got - Want));
            Warm += Want > 0.0;
            Overlaps += Sum > Want + 1.0;
        }
    }
    TestTrue(FString::Printf(TEXT("the largest rise at every point, off by at most %.4f C (%d warm, %d where spots overlap)"), Worst, Warm, Overlaps),
        Worst < 0.05 && Warm > 1000 && Overlaps > 100);
    TestEqual(TEXT("nothing far away"), Line.At(Origin + FVector(500, 0, 0), 7), 0.0f);

    TArray<FDrawnSpot> Bad;
    Bad.Init(Spots[0], 3);
    Bad[0].Rise_C = 0.0f;
    Bad[1].Rise_C = NAN;
    Bad[2].HalfExtent_cm.X = 0.0;
    TestEqual(TEXT("no rise, a rise that is no number and a flat shape are left out"), FHeatLines(Bad, Origin).Lines[0].V[0], 0.0f);
    TestEqual(TEXT("an empty line warms nothing"), FHeatLines({}, Origin).At(Origin), 0.0f);
    TArray<FDrawnSpot> Many;
    Many.Init(Spots[0], MaxSpotsPerLine + 6);
    TestEqual(TEXT("at most 24 to a line"), FHeatLines(Many, Origin).Lines[0].V[0], static_cast<float>(MaxSpotsPerLine));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseGroupsTest, "RealisticSensors.Thermal.Use.Groups", TestFlags)
bool FRSThermalUseGroupsTest::RunTest(const FString& Parameters)
{
    TestTrue(TEXT("one line for every 24 spots, one at least and ten at most"), LinesFor(0) == 1 && LinesFor(24) == 1 && LinesFor(25) == 2
        && LinesFor(240) == 10 && LinesFor(1000) == 10);

    const FVector Origin(-35000.0, 61000.0, 200.0);
    FRandomStream Random(240);
    auto Make = [&](int32 Num)
    {
        TArray<FDrawnSpot> Spots;
        for (int32 i = 0; i < Num; ++i)
        {
            const EThermalUseShape Shape = static_cast<EThermalUseShape>(i % 3);
            Spots.Add(FDrawnSpot{ FTransform(FRotator(Random.FRandRange(-90, 90), Random.FRandRange(-180, 180), 0), Origin + FVector(Random.FRandRange(-400, 400), Random.FRandRange(-250, 250), Random.FRandRange(-60, 60))),
                FVector(Random.FRandRange(5, 60), Random.FRandRange(5, 60), Random.FRandRange(5, 60)), Shape, static_cast<float>(Random.FRandRange(0.05f, 1.0f)),
                i % 6 == 2 ? 0.5f : 0.0f, static_cast<float>(Random.FRandRange(1.0f, 30.0f)), i % 11 == 0 ? 7 : INDEX_NONE, nullptr, INDEX_NONE });
        }
        return Spots;
    };
    // Lines scattered over the picture, as an object has them that grew beside others.
    const int32 Numbers[] = { 4001, 3900, 4090, 3999, 3841, 4000, 4002, 3950, 4095, 3907 };
    for (const int32 Num : { 25, 100, 239, 240 })
    {
        const TArray<FDrawnSpot> Spots = Make(Num);
        const FHeatLines Object(Spots, Origin, MakeArrayView(Numbers, LinesFor(Num)));
        int32 Held = 0, Most = 0, Groups = 0;
        for (const Branch::FLine& Line : Object.Lines) { Held += static_cast<int32>(Line.V[0]); Most = FMath::Max(Most, static_cast<int32>(Line.V[0])); }
        // Every spot inside its group's ball: read back from the lines, each spot found again by its rise.
        double Outside = -1.0;
        for (int32 g = 0; g < Object.Lines.Num(); ++g)
        {
            const float* const Ball = &Object.Lines[0].V[(GroupTexel + 2 * g) * 4];
            Groups += Ball[3] > 0.0f;
            const Branch::FLine& Line = Object.Lines[Object.Numbers.IndexOfByKey(static_cast<int32>(Ball[4]))];
            for (int32 i = 0; i < static_cast<int32>(Line.V[0]); ++i)
            {
                const FDrawnSpot* const S = Spots.FindByPredicate([&](const FDrawnSpot& X) { return X.Rise_C == Line.V[(1 + i * SpotTexels) * 4 + 12]; });
                if (!S) { AddError(TEXT("a packed spot is none of the object's")); return false; }
                for (int32 k = 0; k < 400; ++k)   // points of its surface, in its own space
                {
                    FVector q = Random.VRand();
                    if (S->Shape == EThermalUseShape::Box) { q /= q.GetAbsMax(); }
                    if (S->Shape == EThermalUseShape::Cylinder) { q /= FMath::Max(FVector2D(q).Size(), FMath::Abs(q.Z)); }
                    const FVector World = S->World.TransformPosition(q * S->HalfExtent_cm);
                    Outside = FMath::Max(Outside, FVector::Dist(World, Origin + FVector(Ball[0], Ball[1], Ball[2])) - Ball[3]);
                }
            }
        }
        TestTrue(FString::Printf(TEXT("%d spots: all held (%d), at most 24 a line (%d), %d groups, every spot inside its ball (%.3f cm)"), Num, Held, Most, Groups, Outside),
            Held == Num && Most <= MaxSpotsPerLine && Groups == LinesFor(Num) && Outside < 0.0);

        double Worst = 0.0;
        int32 Warm = 0;
        for (int32 i = 0; i < 20000; ++i)
        {
            const FVector P(FVector3f(Origin + FVector(Random.FRandRange(-480, 480), Random.FRandRange(-330, 330), Random.FRandRange(-120, 120))));
            const int32 Column = i % 2 ? 7 : 0;
            double Want = 0.0;
            for (const FDrawnSpot& S : Spots) { if (S.OnlyColumn == INDEX_NONE || S.OnlyColumn == Column) { Want = FMath::Max(Want, Alone_C(S, P)); } }
            Worst = FMath::Max(Worst, FMath::Abs(Object.At(P, Column) - Want));
            Warm += Want > 0.0;
        }
        TestTrue(FString::Printf(TEXT("%d spots: as a plain loop over all of them, off by at most %.4f C (%d warm)"), Num, Worst, Warm), Worst < 0.05 && Warm > 500);
    }

    const TArray<FDrawnSpot> Few = Make(MaxSpotsPerLine);
    const FHeatLines One(Few, Origin);
    bool bInOrder = One.Lines[0].V[0] == MaxSpotsPerLine;
    for (int32 i = 0; i < Few.Num(); ++i) { bInOrder &= One.Lines[0].V[(1 + i * SpotTexels) * 4 + 12] == Few[i].Rise_C; }
    TestTrue(TEXT("24 spots are one group, in their own order"), bInOrder && One.Lines[0].V[(GroupTexel + 2) * 4 + 3] == 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUsePictureTest, "RealisticSensors.Thermal.Use.Picture", TestFlags)
bool FRSThermalUsePictureTest::RunTest(const FString& Parameters)
{
    // A picture 40 cm wide and 20 high on a wall that faces +X, 6 cm deep either way: right is the spot's X, down its Y. Who
    // looks at that wall has -Y on the right, so a spot thrown from the front never shows its picture mirrored.
    const FVector Origin(5000.0, 300.0, 100.0);
    const FQuat OnWall = FRotationMatrix::MakeFromXY(FVector(0, -1, 0), FVector(0, 0, -1)).ToQuat();
    TestTrue(TEXT("precondition: it is thrown from +X"), OnWall.GetAxisZ().Equals(FVector(1, 0, 0), 1e-6));
    TArray<FDrawnSpot> Spots = { FDrawnSpot{ FTransform(OnWall, Origin), FVector(20, 10, 6), EThermalUseShape::Picture, 0.5f, 0.0f, 10.0f, INDEX_NONE, nullptr, 63 } };
    const FHeatLines Lines(Spots, Origin);
    int32 Tile = INDEX_NONE;
    FVector2f UV(-1.0f);
    float Mip = -1.0f;
    auto Ramp = [&](int32 InTile, FVector2f InUV, float InMip) { Tile = InTile; UV = InUV; Mip = InMip; return InUV.X; };
    auto At = [&](const FVector& Off, const FVector& Normal = FVector(1, 0, 0), float Pixel_cm = 0.0f)
    {
        Tile = INDEX_NONE;
        return Lines.At(FSurfacePoint{ FVector3f(Origin + Off), FVector3f(Normal), Pixel_cm, 0 }, Ramp);
    };
    TestTrue(TEXT("its middle"), FMath::IsNearlyEqual(At(FVector::ZeroVector), 5.0f, 0.01f) && Tile == 63 && UV.Equals(FVector2f(0.5f), 1e-4f));
    TestTrue(TEXT("to the right and up"), FMath::IsNearlyEqual(At(FVector(0, -10, 5)), 7.5f, 0.01f) && UV.Equals(FVector2f(0.75f, 0.25f), 1e-4f));
    TestTrue(TEXT("nothing beside it"), At(FVector(0, 20.5, 0)) == 0.0f && Tile == INDEX_NONE && At(FVector(0, 0, 10.5)) == 0.0f);

    TestTrue(TEXT("as warm on a surface that leans by an hour"), FMath::IsNearlyEqual(At(FVector::ZeroVector, FVector(FMath::Cos(1.0), FMath::Sin(1.0), 0)), 5.0f, 0.01f));
    const float Grazing = At(FVector::ZeroVector, FVector(0.15, FMath::Sqrt(1.0 - 0.15 * 0.15), 0));
    TestTrue(FString::Printf(TEXT("half as warm near edge-on (%.3f)"), Grazing), FMath::IsNearlyEqual(Grazing, 2.5f, 0.02f));
    TestEqual(TEXT("cold edge-on"), At(FVector::ZeroVector, FVector(0, 1, 0)), 0.0f);
    TestEqual(TEXT("cold on the back of a thin wall"), At(FVector(-1, 0, 0), FVector(-1, 0, 0)), 0.0f);

    TestTrue(TEXT("full to half its depth"), FMath::IsNearlyEqual(At(FVector(-2.9, 0, 0)), 5.0f, 0.01f));
    const float Deep = At(FVector(-4.5, 0, 0));
    TestTrue(FString::Printf(TEXT("half as warm at three quarters (%.3f)"), Deep), FMath::IsNearlyEqual(Deep, 2.5f, 0.02f));
    TestTrue(TEXT("nothing deeper, nor farther out"), At(FVector(-6.1, 0, 0)) == 0.0f && At(FVector(6.1, 0, 0)) == 0.0f);

    // 256 texels over 20 cm down: 12.8 a cm.
    At(FVector::ZeroVector, FVector(1, 0, 0), 0.05f);
    TestEqual(TEXT("a pixel smaller than a texel reads the picture itself"), Mip, 0.0f);
    At(FVector::ZeroVector, FVector(1, 0, 0), 4.0f / 12.8f);
    TestTrue(TEXT("one over four texels reads the second mip"), FMath::IsNearlyEqual(Mip, 2.0f, 0.001f));
    At(FVector::ZeroVector, FVector(1, 0, 0), 100.0f);
    TestEqual(TEXT("one far away reads the last"), Mip, static_cast<float>(RS::Thermal::Pictures::NumMips - 1));

    Spots[0].Tile = INDEX_NONE;
    TestEqual(TEXT("without a tile it is left out"), FHeatLines(Spots, Origin).Lines[0].V[0], 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseTilesTest, "RealisticSensors.Thermal.Use.Tiles", TestFlags)
bool FRSThermalUseTilesTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal::Pictures;
    TArray<TStrongObjectPtr<UTexture2D>> Textures;
    for (int32 i = 0; i <= NumTiles; ++i) { Textures.Emplace(NewObject<UTexture2D>()); }
    FTileBook Tiles;
    Tiles.BeginCapture();
    TSet<int32> Given;
    for (int32 i = 0; i < NumTiles; ++i) { Given.Add(Tiles.TileFor(*Textures[i])); }
    TestTrue(TEXT("64 textures, 64 tiles"), Given.Num() == NumTiles && !Given.Contains(INDEX_NONE));
    TestEqual(TEXT("the 65th in one capture has none"), Tiles.TileFor(*Textures[NumTiles]), static_cast<int32>(INDEX_NONE));
    const int32 Seventh = Tiles.TileFor(*Textures[7]);
    Tiles.Tiles[Seventh].QueuedIn = Tiles.Capture;
    Tiles.BeginCapture();
    TestTrue(TEXT("a texture keeps its tile and what it holds"), Tiles.TileFor(*Textures[7]) == Seventh && Tiles.Tiles[Seventh].QueuedIn != 0);

    // Every texture but the 7th and the 20th is asked for again: the 65th takes the 20th's place, which was asked for longest ago.
    const int32 Twentieth = Tiles.Tiles[20].Texture.Get() == Textures[20].Get() ? 20 : INDEX_NONE;
    for (int32 i = 0; i < NumTiles; ++i) { if (i != 20) { Tiles.TileFor(*Textures[i]); } }
    TestEqual(TEXT("another capture's 65th takes the tile asked for longest ago"), Tiles.TileFor(*Textures[NumTiles]), Twentieth);
    TestTrue(TEXT("...which does not hold it yet"), Tiles.Tiles[Twentieth].QueuedIn == 0 && Tiles.Tiles[Twentieth].Texture.Get() == Textures[NumTiles].Get());

    // A texture that goes away: its tile is the next one given, before any that is only older.
    Tiles.BeginCapture();
    Textures[33].Reset();
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
    TestFalse(TEXT("precondition: it has gone"), Tiles.Tiles[33].Texture.IsValid());
    TestEqual(TEXT("its tile is free"), Tiles.TileFor(*Textures[20]), 33);

    TArray<FTileDraw> Draws;
    ENoTile Why = ENoTile::NotReady;
    TestTrue(TEXT("no picture is refused"), TileToDraw(nullptr, nullptr, Draws, Why) == INDEX_NONE && Why == ENoTile::NotAPicture);
    TestTrue(TEXT("a cube is refused"), TileToDraw(NewObject<UTextureCube>(), nullptr, Draws, Why) == INDEX_NONE && Why == ENoTile::NotAPicture);
    TestTrue(TEXT("the sheet is no picture of its own"), TileToDraw(Textures[0].Get(), Textures[0].Get(), Draws, Why) == INDEX_NONE && Why == ENoTile::NotAPicture);
    SetUsesPictures(*Textures[1], true);
    SetUsesPictures(*Textures[2], true);
    Book().BeginCapture();
    TestTrue(TEXT("a texture with nothing in it yet is waited for"), TileToDraw(Textures[0].Get(), nullptr, Draws, Why) == INDEX_NONE && Why == ENoTile::NotReady && Draws.Num() == 0);
    auto Holds = [&]() { return Algo::CountIf(Book().Tiles, [](const FTileBook::FTile& Tile) { return Tile.Texture.IsValid(); }); };
    SetUsesPictures(*Textures[1], false);
    TestEqual(TEXT("one of two sensors stops: the tile stays"), static_cast<int32>(Holds()), 1);
    SetUsesPictures(*Textures[2], false);
    TestEqual(TEXT("the last one stops: every tile is free"), static_cast<int32>(Holds()), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseSheetTest, "RealisticSensors.Thermal.Use.Sheet", TestFlags)
bool FRSThermalUseSheetTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal::Pictures;
    if (GUsingNullRHI)
    {
        AddInfo(TEXT("no card: nothing to draw with"));
        return true;
    }
    auto Target = [](ETextureRenderTargetFormat Format, int32 Size)
    {
        UTextureRenderTarget2D* const RT = NewObject<UTextureRenderTarget2D>();
        RT->RenderTargetFormat = Format;
        RT->ClearColor = FLinearColor::Black;
        RT->bAutoGenerateMips = true;
        RT->InitAutoFormat(Size, Size);
        return TStrongObjectPtr<UTextureRenderTarget2D>(RT);
    };
    auto SceneRender = []()   // what the next scene render does to every render target that is new
    {
        ENQUEUE_RENDER_COMMAND(RsTestDeferredClears)([](FRHICommandListImmediate& RHICmdList) { FDeferredUpdateResource::UpdateResources(RHICmdList); });
        FlushRenderingCommands();
    };

    // A large render target, white at its full size, its mips still black.
    const TStrongObjectPtr<UTextureRenderTarget2D> Live = Target(RTF_RGBA8, 2048);
    SceneRender();
    ENQUEUE_RENDER_COMMAND(RsTestFillMipZero)([Resource = Live->GameThread_GetRenderTargetResource()](FRHICommandListImmediate& RHICmdList)
    {
        FRHITexture* const RHI = Resource->GetRenderTargetTexture();
        RHICmdList.Transition(FRHITransitionInfo(RHI, ERHIAccess::Unknown, ERHIAccess::UAVCompute));
        const FUnorderedAccessViewRHIRef View = RHICmdList.CreateUnorderedAccessView(RHI, FRHIViewDesc::CreateTextureUAV().SetDimensionFromTexture(RHI).SetMipLevel(0));
        RHICmdList.ClearUAVFloat(View, FVector4f(1, 1, 1, 1));
        RHICmdList.Transition(FRHITransitionInfo(RHI, ERHIAccess::UAVCompute, ERHIAccess::SRVMask));
    });
    const TStrongObjectPtr<UTexture2D> Still(UTexture2D::CreateTransient(256, 256, PF_G8));
    void* const Texels = Still->GetPlatformData()->Mips[0].BulkData.Lock(LOCK_READ_WRITE);
    FMemory::Memset(Texels, 128, 256 * 256);
    Still->GetPlatformData()->Mips[0].BulkData.Unlock();
    Still->SRGB = false;
    Still->UpdateResource();
    FlushRenderingCommands();
    FRHITexture* const StillRHI = Still->GetResource()->TextureRHI;
    const uint32 Before = StillRHI->GetRefCount();

    // The first capture of a process: the sheet is new, its clear has not run, and runs right after.
    const TStrongObjectPtr<UTextureRenderTarget2D> Sheet = Target(RTF_R8, SheetTexels);
    SetUsesPictures(*Sheet, true);
    Book().BeginCapture();
    TArray<FTileDraw> Draws;
    ENoTile Why = ENoTile::NotReady;
    const int32 LiveTile = TileToDraw(Live.Get(), Sheet.Get(), Draws, Why), StillTile = TileToDraw(Still.Get(), Sheet.Get(), Draws, Why);
    if (!TestTrue(TEXT("both have a tile at once"), LiveTile != INDEX_NONE && StillTile != INDEX_NONE && Draws.Num() == 2)) { return false; }
    EnqueueDraws(*Sheet, MoveTemp(Draws));
    SceneRender();
    TArray<FColor> Read;
    Sheet->GameThread_GetRenderTargetResource()->ReadPixels(Read, FReadSurfaceDataFlags(RCM_UNorm));
    if (!TestEqual(TEXT("the sheet was read"), Read.Num(), SheetTexels * SheetTexels)) { return false; }
    auto Mid = [&](int32 Tile) { return static_cast<int32>(Read[(Tile / TilesX * TileTexels + 128) * SheetTexels + Tile % TilesX * TileTexels + 128].R); };
    TestEqual(TEXT("a picture is in its tile after the clear"), Mid(StillTile), 128);
    TestEqual(TEXT("a render target is read at its full size, not by its black mips"), Mid(LiveTile), 255);
    const uint32 During = StillRHI->GetRefCount();
    SetUsesPictures(*Sheet, false);
    FlushRenderingCommands();
    TestTrue(FString::Printf(TEXT("held while it is in use, and not after (%u, %u, %u)"), Before, During, StillRHI->GetRefCount()), During > Before && StillRHI->GetRefCount() == Before);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseShaderNumbersTest, "RealisticSensors.Thermal.Use.ShaderNumbers", TestFlags)
bool FRSThermalUseShaderNumbersTest::RunTest(const FString& Parameters)
{
    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("RealisticSensors"));
    FString Shader;
    if (!TestTrue(TEXT("ThermalSide.ush was read"), Plugin.IsValid()
            && FFileHelper::LoadFileToString(Shader, *(Plugin->GetBaseDir() / TEXT("Shaders/Private/ThermalSide.ush"))))) { return false; }
    for (const FString& Want : {
        FString::Printf(TEXT("static const int HeatColumn = %d;"), Branch::HeatColumn),
        FString::Printf(TEXT("static const int MaxHeatSpots = %d;"), MaxSpotsPerLine),
        FString::Printf(TEXT("static const int MaxHeatGroups = %d;"), MaxLinesPerObject),
        FString::Printf(TEXT("static const int HeatGroupTexel = %d;"), GroupTexel),
        FString::Printf(TEXT("static const int HeatShapeNumbers = %d;"), ShapeNumbers),
        FString::Printf(TEXT("static const float HeatPictureFacing = %.1f;"), PictureFacing),
        FString::Printf(TEXT("static const int PictureTileTexels = %d;"), RS::Thermal::Pictures::TileTexels),
        FString::Printf(TEXT("static const int PictureTilesX = %d;"), RS::Thermal::Pictures::TilesX),
        FString::Printf(TEXT("static const int PictureMips = %d;"), RS::Thermal::Pictures::NumMips) })
    {
        TestTrue(FString::Printf(TEXT("the shader says: %s"), *Want), Shader.Contains(Want, ESearchCase::CaseSensitive));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseTableRoomTest, "RealisticSensors.Thermal.Use.TableRoom", TestFlags)
bool FRSThermalUseTableRoomTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal::Branch;
    TestEqual(TEXT("the heat column is the picture's last"), HeatColumn, 63);
    TestEqual(TEXT("62 library types"), MaxLibraryTypes, 62);
    TestEqual(TEXT("the first place is the last line"), HeatLine(0), TableRows - 1);
    TestEqual(TEXT("the last place is the first heat line"), HeatLine(MaxHeatLines - 1), FirstHeatLine);

    FSensorCells B;
    B.BeginResolve();
    B.SetDefault(0, 1);
    bool bConflict = false;
    const FCell Plain[] = { { 0, 1 } }, Own[] = { { 0, 5 } }, Used[] = { { 0, 1 }, { HeatColumn, HeatLine(0) } };
    TestTrue(TEXT("an object with its kind's values has no key"), B.KeyFor(Plain, bConflict).IsEmpty());
    TestEqual(TEXT("an object without heat has the key it always had"), B.KeyFor(Own, bConflict), FString(TEXT("0:5;")));
    const FString Key = B.KeyFor(Used, bConflict);
    TestFalse(TEXT("the same object in use has a key"), Key.IsEmpty());
    B.EndResolve();
    const TArray<bool> Read = B.LinesRead();
    TestTrue(TEXT("its value set's line is read"), Read[1] && Read[5]);
    TestFalse(TEXT("its heat line is no value set's"), Read[HeatLine(0)]);
    TestTrue(TEXT("and no heat line is"), !Read.Contains(true) || Read.FindLast(true) < FirstHeatLine);
    const FString Other(TEXT("0:5;"));
    const TArray<float> T = B.BuildTexels([&](int32 Row) { return Row == 1 ? &Key : Row == 2 ? &Other : nullptr; });
    TestEqual(TEXT("its row names the heat line"), T[1 * IndexColumns + HeatColumn], static_cast<float>(HeatLine(0)));
    TestEqual(TEXT("another object's names none"), T[2 * IndexColumns + HeatColumn], 0.0f);
    TestEqual(TEXT("nor does the row of no number"), T[HeatColumn], 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseRowsTest, "RealisticSensors.Thermal.Use.Rows", TestFlags)
bool FRSThermalUseRowsTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal::Branch;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Thermal = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!TestNotNull(TEXT("the thermal subsystem"), Thermal)) { return false; }
    UMaterial* Switched = RealisticSensorsTests::MakeSwitchedMaterial(TEXT("RsUseTestPaint"));
    auto Spawn = [&](const TCHAR* Tag, double X)
    {
        AActor* Actor = Fx.World->SpawnActor<AActor>();
        AddBlock(Actor, FVector(450, 180, 150), Switched);
        Actor->SetActorLocation(FVector(X, 0, 0));
        if (Tag) { Actor->Tags.Add(FName(Tag)); }
        return Actor;
    };
    AActor* Car = Spawn(nullptr, 500);
    AActor* Plain = Spawn(nullptr, 1000);
    AActor* Warm = Spawn(TEXT("RS_Thermal=40"), 1500);

    UTestRenderNotingThermalSensor* S = NewObject<UTestRenderNotingThermalSensor>(Fx.HostActor, TEXT("UseRows"));
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    S->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    static_cast<UCameraSensorBase*>(S)->InitializeSensor();
    if (!TestTrue(TEXT("precondition: the sensor started under this RHI"), S->IsInitialized())) { return false; }
    UThermalSensor* T = S;   // the members this test reads are the sensor class's own
    auto Picture = [&]()
    {
        T->NoteBranchSceneChanges(*Fx.World);
        T->UpdateBranchHeatSlots(*Fx.World);
        T->ResolveStaleBranchRows(*Fx.World);
        T->UpdateBranchWorldRows(*Fx.World);
    };
    auto KeyOf = [&](const AActor* Actor, int32 Which = 0)
    {
        TArray<UStaticMeshComponent*> Meshes;
        Actor->GetComponents<UStaticMeshComponent>(Meshes);
        const auto* State = T->BranchStates.Find(TObjectKey<UPrimitiveComponent>(Meshes[Which]));
        return State ? State->Key : FString(TEXT("not walked"));
    };
    auto HeatCell = [](int32 Slot) { return FString::Printf(TEXT("%d:%d;"), HeatColumn, HeatLine(Slot)); };

    Picture();
    const FString CarBefore = KeyOf(Car), PlainBefore = KeyOf(Plain), WarmBefore = KeyOf(Warm);
    const TArray<float> IndexBefore = T->BranchIndexTexels;
    TestEqual(TEXT("no object in use, no slot"), T->BranchHeatSlots.Num(), 0);

    Car->Tags.Add(FName("RS_ThermalUse=Car,speed=40"));
    Thermal->RescanActorForThermalTags(Car);
    Picture();
    TestTrue(FString::Printf(TEXT("the car names its heat line (%s)"), *KeyOf(Car)), KeyOf(Car).EndsWith(HeatCell(0)));
    TestEqual(TEXT("the plain object keeps its key"), KeyOf(Plain), PlainBefore);
    TestEqual(TEXT("the tagged one too"), KeyOf(Warm), WarmBefore);
    AddBlock(Car, FVector(20, 20, 20), Switched);
    Picture();
    TestTrue(TEXT("a mesh the car gains is warm too"), KeyOf(Car, 1).EndsWith(HeatCell(0)));

    AActor* Second = Spawn(TEXT("RS_ThermalUse=ElectricCar"), 2000);
    Thermal->RescanActorForThermalTags(Second);
    Picture();
    TestTrue(TEXT("a second car has the next slot"), KeyOf(Second).EndsWith(HeatCell(1)));
    Car->Tags.Empty();
    Thermal->RescanActorForThermalTags(Car);
    Picture();
    TestEqual(TEXT("the first car, its tag gone, reads as before"), KeyOf(Car), CarBefore);
    TestTrue(TEXT("the second keeps its slot"), KeyOf(Second).EndsWith(HeatCell(1)));
    Second->Destroy();
    Picture();
    TestEqual(TEXT("no slot is left when both are gone"), T->BranchHeatSlots.Num(), 0);
    TestTrue(TEXT("and the index picture is the first one"), T->BranchIndexTexels == IndexBefore);

    // ---- an object with many spots: its lines come and go, and its first stays ----
    auto Hand = [&](AActor* Actor, int32 NumSpots)
    {
        UThermalUseComponent* Use = Actor->FindComponentByClass<UThermalUseComponent>();
        if (!Use)
        {
            Use = NewObject<UThermalUseComponent>(Actor);
            Use->Preset = EThermalUsePreset::Custom;
            Actor->AddInstanceComponent(Use);
            Use->RegisterComponent();
        }
        Use->Spots.Init(FThermalUseSpot(), NumSpots);
    };
    auto LinesOf = [&](const AActor* Actor)
    {
        const int32 Slot = T->BranchHeatSlotOf(*Actor);
        return Slot == INDEX_NONE ? TArray<int32>() : TArray<int32>(T->BranchHeatSlots[Slot].Lines);
    };
    AActor* Wall = Spawn(nullptr, 3000);
    AActor* Beside = Spawn(nullptr, 3500);
    Hand(Wall, 24);
    Hand(Beside, 30);
    Picture();
    TestTrue(TEXT("24 spots take one line, 30 the next two"), LinesOf(Wall) == TArray<int32>{ 0 } && LinesOf(Beside) == TArray<int32>{ 1, 2 });
    const FString WallKey = KeyOf(Wall), BesideKey = KeyOf(Beside);
    Hand(Wall, 73);
    Picture();
    TestTrue(TEXT("one that grows gains lines elsewhere"), LinesOf(Wall) == TArray<int32>{ 0, 3, 4, 5 } && LinesOf(Beside) == TArray<int32>{ 1, 2 });
    TestTrue(TEXT("...and both rows stand"), KeyOf(Wall) == WallKey && KeyOf(Beside) == BesideKey && T->BranchTouchedActors.Num() == 0);
    Hand(Beside, 3);
    Hand(Wall, 100);
    Picture();
    TestTrue(TEXT("a line given back is taken again"), LinesOf(Beside) == TArray<int32>{ 1 } && LinesOf(Wall) == TArray<int32>{ 0, 3, 4, 5, 2 });
    Wall->Destroy();
    Beside->Destroy();
    Picture();
    TestEqual(TEXT("and none is held when both are gone"), T->BranchHeatSlots.Num(), 0);

    // ---- what a frame names of an object with pictures ----
    AActor* Door = Spawn(nullptr, 3000);
    Hand(Door, 6);
    UThermalUseComponent* const Pictured = Door->FindComponentByClass<UThermalUseComponent>();
    const TStrongObjectPtr<UTexture2D> Empty(NewObject<UTexture2D>());
    T->PictureSheetRT = LoadObject<UTextureRenderTarget2D>(nullptr, TEXT("/RealisticSensors/Rendering/RT_ThermalPictures.RT_ThermalPictures"));   // no capture ran
    UTexture* const Given[] = { nullptr, nullptr, NewObject<UTextureCube>(), Empty.Get(), T->PictureSheetRT.Get(), nullptr };
    for (int32 i = 0; i < 6; ++i)
    {
        FThermalUseSpot& Spot = Pictured->Spots[i];
        Spot.Name = FName(TEXT("spot"), i + 1);
        Spot.Shape = i == 0 || i == 5 ? EThermalUseShape::Box : EThermalUseShape::Picture;   // the 1st and the last are none
        Spot.Picture = Given[i];
    }
    Picture();
    AddExpectedMessage(TEXT("its picture is not given"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessage(TEXT("which is no plain 2D texture"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessage(TEXT("which is the picture sheet itself"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessage(TEXT("is not ready after 300 captures"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    auto Place = [&]()
    {
        RS::Thermal::Pictures::Book().BeginCapture();
        TArray<RS::Thermal::Use::FDrawnSpot> Spots = Pictured->DrawnSpots([](FName) { return INDEX_NONE; });
        TArray<RS::Thermal::Pictures::FTileDraw> Draws;
        return T->PlaceBranchPictures(T->BranchHeatSlots[T->BranchHeatSlotOf(*Door)], Spots, Draws) && Draws.Num() == 0;
    };
    TestTrue(TEXT("it has pictures, and none can be drawn"), Place());
    for (int32 i = 0; i < RS::Thermal::Pictures::MaxWaits + 5; ++i) { Place(); }
    TArray<FThermalUseRecord> OfDoor;
    T->RecordHeatFromUse(OfDoor);
    TestTrue(TEXT("a frame names the spots that are drawn, and no picture without a tile"), OfDoor.Num() == 1 && OfDoor[0].Spots.Num() == 2
        && OfDoor[0].Spots[0].Name == Pictured->Spots[0].Name && OfDoor[0].Spots[1].Name == Pictured->Spots[5].Name);
    Pictured->Spots.RemoveAt(5);
    Pictured->Spots.RemoveAt(0);
    Picture();
    Place();
    OfDoor.Reset();
    T->RecordHeatFromUse(OfDoor);
    TestEqual(TEXT("an object with nothing drawn is not named"), OfDoor.Num(), 0);
    Door->Destroy();
    Picture();

    // More than a sensor draws: the nearest 256 to the camera (at the world's origin), one Warning.
    AddExpectedMessage(TEXT("257 objects carry heat from use and need 257 heat lines"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TArray<AActor*> Cars;
    for (int32 i = 0; i <= MaxHeatLines; ++i)
    {
        Cars.Add(Spawn(TEXT("RS_ThermalUse=Car"), 100000 - 100 * i));
        Thermal->RescanActorForThermalTags(Cars.Last());
    }
    Picture();
    Picture();
    TestEqual(TEXT("256 slots"), T->BranchHeatSlots.Num(), MaxHeatLines);
    TestEqual(TEXT("the farthest is drawn unused"), T->BranchHeatSlotOf(*Cars[0]), static_cast<int32>(INDEX_NONE));
    TestTrue(TEXT("the nearest is drawn warm"), T->BranchHeatSlotOf(*Cars.Last()) != INDEX_NONE);
    // The farthest that holds a slot stands at 99900. One that comes nearer than it, but not by a tenth, waits.
    Cars[0]->SetActorLocation(FVector(90000, 0, 0));
    Picture();
    TestTrue(TEXT("a car keeps its slot from one that is not a tenth nearer"), T->BranchHeatSlotOf(*Cars[1]) != INDEX_NONE && T->BranchHeatSlotOf(*Cars[0]) == INDEX_NONE);
    Cars[0]->SetActorLocation(FVector(89000, 0, 0));
    Picture();
    TestTrue(TEXT("...and gives it to one that is"), T->BranchHeatSlotOf(*Cars[1]) == INDEX_NONE && T->BranchHeatSlotOf(*Cars[0]) != INDEX_NONE);
    Cars[0]->SetActorLocation(FVector(100000, 0, 0));
    Picture();
    TestTrue(TEXT("...which holds it in turn"), T->BranchHeatSlotOf(*Cars[1]) == INDEX_NONE && T->BranchHeatSlotOf(*Cars[0]) != INDEX_NONE);

    // ---- what a frame names, and a mode changed while the sensor runs ----
    // A name no file can have: the clean-up would change it, so the actor is exported under its own.
    AddExpectedMessage(TEXT("carries RS_Name 'my car/1', which is not a safe folder name"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    Cars.Last()->Tags.Add(FName("RS_Name:my car/1"));
    TArray<FThermalUseRecord> Records;
    T->RecordHeatFromUse(Records);
    TestEqual(TEXT("a record for each slot"), Records.Num(), MaxHeatLines);
    const FString Exported = FRsNameRegistry::NameForLookup(Cars.Last());
    TestTrue(FString::Printf(TEXT("an actor is named as TrackedActors names it (%s)"), *Exported), Exported == Cars.Last()->GetName()
        && Records.ContainsByPredicate([&](const FThermalUseRecord& R) { return R.Actor == Exported; }));
    const FString WarmKey = KeyOf(Cars.Last());
    S->Config.SourceMode = EThermalSourceMode::Stencil;
    Records.Reset();
    T->RecordHeatFromUse(Records);
    TestTrue(TEXT("in stencil mode a frame names none"), Records.Num() == 0 && T->BranchHeatSlots.Num() == 0);
    S->Config.SourceMode = EThermalSourceMode::Material;
    Picture();
    T->RecordHeatFromUse(Records);
    TestTrue(FString::Printf(TEXT("back in material mode it is warm again (%s, before %s)"), *KeyOf(Cars.Last()), *WarmKey),
        Records.Num() == MaxHeatLines && KeyOf(Cars.Last()).EndsWith(HeatCell(T->BranchHeatSlotOf(*Cars.Last()))));

    // An object is drawn whole or not at all: ten lines for the nearest take ten cars' places; nearer than all but it, one that
    // finds five left is not drawn, nor is any behind it.
    AActor* Near = Spawn(nullptr, 300);
    Hand(Near, MaxSpots);
    Picture();
    TestTrue(TEXT("240 spots take ten lines"), LinesOf(Near).Num() == MaxLinesPerObject && T->BranchHeatSlots.Num() == MaxHeatLines - MaxLinesPerObject + 1);
    for (int32 i = 1; i < Cars.Num(); ++i) { Cars[i]->Destroy(); }
    TArray<AActor*> Walls;
    for (int32 i = 0; i < 25; ++i) { Walls.Add(Spawn(nullptr, 1000 + 1000 * i)); Hand(Walls.Last(), MaxSpots); }
    Picture();
    int32 Lines = 0;
    for (const AActor* W : Walls) { Lines += LinesOf(W).Num(); }
    TestTrue(FString::Printf(TEXT("of 26 walls the nearest 25 are drawn whole (%d lines), and the car behind them is not"), Lines), Lines == 240
        && LinesOf(Walls.Last()).Num() == 0 && LinesOf(Near).Num() == 10 && T->BranchHeatSlotOf(*Cars[0]) == INDEX_NONE);
    static_cast<UCameraSensorBase*>(S)->ShutdownSensor();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseComponentTest, "RealisticSensors.Thermal.Use.Component", TestFlags)
bool FRSThermalUseComponentTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Thermal = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!TestNotNull(TEXT("the thermal subsystem"), Thermal)) { return false; }
    AActor* Car = Fx.World->SpawnActor<AActor>();
    AddBlock(Car, FVector(450, 180, 150));

    // ---- the tag ----
    Car->Tags = { FName("RS_Thermal=40") };
    Thermal->RescanActorForThermalTags(Car);
    TestNull(TEXT("RS_Thermal= is no heat from use"), LiveUse(Car));
    Car->Tags = { FName("RS_ThermalUse=Car,speed=40") };
    TestTrue(TEXT("a good tag is applied"), Thermal->RescanActorForThermalTags(Car));
    UThermalUseComponent* Use = LiveUse(Car);
    if (!TestNotNull(TEXT("the tag makes the component"), Use)) { return false; }
    TestNull(TEXT("...and no thermal object"), Car->FindComponentByClass<UThermalObjectComponent>());
    TestEqual(TEXT("it is the world's"), Thermal->GetThermalUses().Num(), 1);
    TestEqual(TEXT("a tyre starts settled"), RiseOf(Use, TEXT("tyre_front_left")), 12.0f);

    // ---- the thermal clock ----
    Use->bEngineOn = false;
    Use->SpeedOverride_kmh = 0.0f;
    const double Before = Thermal->GetThermalSeconds();
    TestTrue(TEXT("a world that holds only an object in use can be advanced"), Thermal->AdvanceSeconds(240.0, 60.0f).Components > 0);
    TestEqual(TEXT("...by the whole span"), Thermal->GetThermalSeconds(), Before + 240.0);
    const float Bonnet = RiseOf(Use, TEXT("bonnet_rear")), Tyre = RiseOf(Use, TEXT("tyre_front_left"));
    TestTrue(FString::Printf(TEXT("four minutes after the stop the bonnet is warmer (%.2f), the tyre cooler (%.2f)"), Bonnet, Tyre), Bonnet > 15.0f && Tyre < 11.0f);
    Thermal->DiurnalSpinup(1.0f, 0.0f, 60.0f, 1000);
    TestEqual(TEXT("a spin-up leaves the state of use"), RiseOf(Use, TEXT("bonnet_rear")), Bonnet);

    // ---- rescans ----
    Thermal->RescanActorForThermalTags(Car);
    Thermal->RescanWorldForThermalTags();
    TestTrue(TEXT("the same tag again changes nothing"), LiveUse(Car) == Use && !Use->bEngineOn && RiseOf(Use, TEXT("bonnet_rear")) == Bonnet);
    AddExpectedMessage(TEXT("'fast' is not key=value; the tag is refused and nothing is applied"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    Car->Tags = { FName("RS_ThermalUse=Car,fast") };
    TestFalse(TEXT("a bad tag is not applied"), Thermal->RescanActorForThermalTags(Car));
    TestTrue(TEXT("...nothing of it"), LiveUse(Car) == Use && RiseOf(Use, TEXT("bonnet_rear")) == Bonnet);
    Car->Tags = { FName("RS_ThermalUse=Car,parked=5") };
    Thermal->RescanActorForThermalTags(Car);
    TestTrue(TEXT("a changed tag starts it over"), LiveUse(Car) == Use && !Use->bEngineOn && RiseOf(Use, TEXT("bonnet_rear")) != Bonnet
        && RiseOf(Use, TEXT("bonnet_rear")) > 15.0f);
    Car->Tags.Empty();
    Thermal->RescanWorldForThermalTags();
    TestNull(TEXT("its tag gone, the component goes, in a world's rescan too"), LiveUse(Car));
    TestEqual(TEXT("...from the world as well"), Thermal->GetThermalUses().Num(), 0);

    // ---- made by hand ----
    UThermalUseComponent* Own = NewObject<UThermalUseComponent>(Car);
    Own->Preset = EThermalUsePreset::Custom;
    Own->SpeedOverride_kmh = 0.0f;
    FThermalUseSpot Spot;
    Spot.Name = FName("lamp");
    Own->Spots = { Spot };
    Car->AddInstanceComponent(Own);
    Own->RegisterComponent();
    Thermal->RescanActorForThermalTags(Car);
    TestTrue(TEXT("a hand-made component stays without a tag"), LiveUse(Car) == Own);
    TestEqual(TEXT("its own list is in force"), RiseOf(Own, TEXT("lamp")), 10.0f);
    TestTrue(TEXT("it can be parked"), Own->SetParkedSince(0.0f) && !Own->bEngineOn);
    TestFalse(TEXT("not before it was"), Own->SetParkedSince(-1.0f));

    // ---- the measured speed: 10 m/s for five seconds, a jump, then standing ----
    Own->SpeedOverride_kmh = -1.0f;
    FVector At = Car->GetActorLocation();
    for (int32 i = 0; i <= 100; ++i) { At.X += 50.0; Car->SetActorLocation(At); Own->MeasureSpeed(0.05f); }
    TestTrue(FString::Printf(TEXT("36 km/h measured (%.2f)"), Own->GetSpeed_kmh()), FMath::IsNearlyEqual(Own->GetSpeed_kmh(), 36.0f, 0.5f));
    Car->SetActorLocation(At + FVector(0, 50000.0, 0));
    Own->MeasureSpeed(0.05f);
    TestTrue(TEXT("a jump does not count"), FMath::IsNearlyEqual(Own->GetSpeed_kmh(), 36.0f, 0.5f));
    for (int32 i = 0; i < 200; ++i) { Own->MeasureSpeed(0.05f); }
    TestTrue(TEXT("standing"), Own->GetSpeed_kmh() < 0.1f);

    // ---- the place follows the actor, not its scale ----
    Car->SetActorLocationAndRotation(FVector(100, 200, 0), FRotator(0, 90, 0));
    Own->Spots[0].Local = FTransform(FVector(10, 0, 0));
    const TArray<FDrawnSpot> Drawn = Own->DrawnSpots([](FName) { return INDEX_NONE; });
    TestTrue(TEXT("a spot rides on the actor, in cm of the world"), Drawn.Num() == 1 && Drawn[0].World.GetLocation().Equals(FVector(100, 210, 0), 0.01));

    TestEqual(TEXT("the stage clear takes it"), Thermal->ClearAllStageAuthoring(true, false, false, true, {}), 1);
    TestNull(TEXT("...and it is gone"), LiveUse(Car));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseFirstStateTest, "RealisticSensors.Thermal.Use.FirstState", TestFlags)
bool FRSThermalUseFirstStateTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Thermal = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!Thermal || !Api) { AddError(TEXT("the subsystems are missing")); return false; }
    auto Spawn = [&](const TCHAR* Tag)
    {
        AActor* Car = Fx.World->SpawnActor<AActor>();
        AddBlock(Car, FVector(450, 180, 150));
        Car->Tags = { FName(Tag) };
        Thermal->RescanActorForThermalTags(Car);
        return LiveUse(Car);
    };
    // Steps of the world's clock alone: the thermal clock stands the whole time.
    auto Drive = [](UThermalUseComponent* Use, double Metres, float Dt_s)
    {
        Use->GetOwner()->AddActorWorldOffset(FVector(Metres * 100.0, 0, 0));
        Use->MeasureSpeed(Dt_s);
    };

    UThermalUseComponent* Moving = Spawn(TEXT("RS_ThermalUse=Car"));
    TestEqual(TEXT("before any step a car stands: its tyres are cold"), RiseOf(Moving, TEXT("tyre_front_left")), 0.0f);
    Drive(Moving, 0.0, 0.0f);
    TestEqual(TEXT("a step of no length says nothing"), RiseOf(Moving, TEXT("tyre_front_left")), 0.0f);
    Drive(Moving, 1.0, 0.09f);   // 40 km/h
    TestTrue(FString::Printf(TEXT("the first step: as driven, the speed not smoothed (%.2f km/h, tyre %.2f)"), Moving->GetSpeed_kmh(), RiseOf(Moving, TEXT("tyre_front_left"))),
        FMath::IsNearlyEqual(Moving->GetSpeed_kmh(), 40.0f, 0.01f) && FMath::IsNearlyEqual(RiseOf(Moving, TEXT("tyre_front_left")), 12.0f, 0.01f));
    for (int32 i = 0; i < 200; ++i) { Drive(Moving, 1.0, 0.09f); }
    for (int32 i = 0; i < 200; ++i) { Drive(Moving, 0.0, 0.09f); }
    TestTrue(TEXT("it stops: with the thermal clock standing it stays as it was driven"), Moving->GetSpeed_kmh() < 0.1f
        && FMath::IsNearlyEqual(RiseOf(Moving, TEXT("tyre_front_left")), 12.0f, 0.01f));

    // Moved within its first step from where the level has it to where its track starts: a jump, and a move that passes for a speed.
    UThermalUseComponent* Jumped = Spawn(TEXT("RS_ThermalUse=Car"));
    Drive(Jumped, 500.0, 0.09f);
    TestEqual(TEXT("a jump is not a speed"), RiseOf(Jumped, TEXT("tyre_front_left")), 0.0f);
    Drive(Jumped, 1.0, 0.09f);
    TestTrue(TEXT("...the step after it is"), FMath::IsNearlyEqual(RiseOf(Jumped, TEXT("tyre_front_left")), 12.0f, 0.01f));
    UThermalUseComponent* Put = Spawn(TEXT("RS_ThermalUse=Car"));
    Drive(Put, 5.0, 0.09f);
    TestEqual(TEXT("a car put on its mark reads as driven for one step"), RiseOf(Put, TEXT("tyre_front_left")), 22.0f);
    Drive(Put, 0.0, 0.09f);
    TestEqual(TEXT("...and as standing from the next on"), RiseOf(Put, TEXT("tyre_front_left")), 0.0f);

    // A speed or a parking time that was given stands.
    for (const TPair<const TCHAR*, float>& Given : { TPair<const TCHAR*, float>{ TEXT("RS_ThermalUse=Car,speed=110"), 22.0f }, { TEXT("RS_ThermalUse=Car,speed=0"), 0.0f } })
    {
        UThermalUseComponent* Use = Spawn(Given.Key);
        Drive(Use, 1.0, 0.09f);
        TestEqual(Given.Key, RiseOf(Use, TEXT("tyre_front_left")), Given.Value);
    }
    UThermalUseComponent* Parked = Spawn(TEXT("RS_ThermalUse=Car,parked=5"));
    const float Before = RiseOf(Parked, TEXT("tyre_front_left"));
    Drive(Parked, 1.0, 0.09f);
    TestTrue(TEXT("parked= stands too"), Before > 5.0f && RiseOf(Parked, TEXT("tyre_front_left")) == Before);

    // set_thermal_use before anything asked for the spots: they start at the state before the call.
    UThermalUseComponent* Told = Spawn(TEXT("RS_ThermalUse=Car,speed=40"));
    const auto Reply = RealisticSensorsTests::PostRpc(Api, FString::Printf(TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "set_thermal_use", "params": {"actor": "%s", "speed_kmh": null, "engine": false}})"),
        *Told->GetOwner()->GetName()));
    TestTrue(TEXT("the call is taken"), Reply.ErrorMessage().IsEmpty() && !Told->bEngineOn && Told->SpeedOverride_kmh < 0.0f);
    TestTrue(TEXT("a change before the first picture starts from the state before it"), RiseOf(Told, TEXT("tyre_front_left")) == 12.0f && RiseOf(Told, TEXT("exhaust_tip")) == 30.0f);
    Drive(Told, 0.0, 0.09f);
    TestEqual(TEXT("...and the first speed seen does not undo it"), RiseOf(Told, TEXT("tyre_front_left")), 12.0f);
    Told->Advance(3600.0);
    TestTrue(TEXT("...which the thermal clock follows"), RiseOf(Told, TEXT("tyre_front_left")) < 1.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUsePartsTest, "RealisticSensors.Thermal.Use.Parts", TestFlags)
bool FRSThermalUsePartsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Thermal = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!TestNotNull(TEXT("the thermal subsystem"), Thermal)) { return false; }
    auto DrawnOf = [](UThermalUseComponent* Use) { return Use->DrawnSpots([](FName) { return INDEX_NONE; }); };

    // ---- a wheel that comes off ----
    AActor* Car = Fx.World->SpawnActor<AActor>();
    AddBlock(Car, FVector(450, 180, 150));
    const FVector Hub(140, -75, -43);
    auto AddWheel = [&]()
    {
        USceneComponent* Wheel = NewObject<USceneComponent>(Car, TEXT("wheel_front_left"));
        Wheel->SetupAttachment(Car->GetRootComponent());
        Wheel->RegisterComponent();
        Wheel->SetWorldLocation(Car->GetActorTransform().TransformPositionNoScale(Hub));
        return Wheel;
    };
    USceneComponent* Wheel = AddWheel();
    Car->Tags = { FName("RS_ThermalUse=Car,speed=40") };
    Thermal->RescanActorForThermalTags(Car);
    UThermalUseComponent* Use = LiveUse(Car);
    if (!TestNotNull(TEXT("the car's component"), Use)) { return false; }
    const int32 Whole = DrawnOf(Use).Num();
    RsNameTestHelpers::FLineCapture Said({ TEXT("no component, bone or socket 'wheel_front_left'") });
    Wheel->DestroyComponent();
    Wheel->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors);
    DrawnOf(Use);
    const TArray<FDrawnSpot> Without = DrawnOf(Use);
    TestEqual(TEXT("its two spots are not drawn"), Without.Num(), Whole - 2);
    TestFalse(TEXT("...on the car's root least of all"), Without.ContainsByPredicate([&](const FDrawnSpot& S) { return S.World.GetLocation().Equals(Car->GetActorLocation(), 1.0); }));
    const TArray<FThermalUseReading> Readings = Use->GetSpotRises();
    TestEqual(TEXT("one line of the log says it"), Said.Lines.Num(), 1);
    TestEqual(TEXT("their readings say so"), Readings.FilterByPredicate([](const FThermalUseReading& R) { return !R.bOnItsPart; }).Num(), 2);
    AddWheel();
    const TArray<FDrawnSpot> Back = DrawnOf(Use);
    TestTrue(TEXT("the wheel is back, and so are they, at its hub"), Back.Num() == Whole && Back.ContainsByPredicate([&](const FDrawnSpot& S)
    {
        return S.World.GetLocation().Equals(Car->GetActorTransform().TransformPositionNoScale(Hub), 0.01);
    }));

    // ---- a car without a size: one Warning, however often it is asked, moved and turned ----
    AddExpectedMessage(TEXT("a car has no side of 0"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AActor* Flat = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* Card = NewObject<UStaticMeshComponent>(Flat);
    Card->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Plane.Plane")));
    Flat->SetRootComponent(Card);
    Flat->AddInstanceComponent(Card);
    Card->RegisterComponent();
    Flat->Tags = { FName("RS_ThermalUse=Car") };
    Thermal->RescanActorForThermalTags(Flat);
    UThermalUseComponent* FlatUse = LiveUse(Flat);
    if (!TestNotNull(TEXT("the flat car's component"), FlatUse)) { return false; }
    for (int32 i = 0; i < 5; ++i)
    {
        Flat->SetActorLocationAndRotation(FVector(1000.0 * i, 0, 0), FRotator(17.0 * i, 40.0 * i, 0));
        TestEqual(TEXT("nothing of it is drawn"), DrawnOf(FlatUse).Num(), 0);
    }
    Card->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    TestTrue(TEXT("with another mesh it is looked at again"), DrawnOf(FlatUse).Num() > 0);

    // ---- a hand-made list that changes ----
    AActor* Machine = Fx.World->SpawnActor<AActor>();
    AddBlock(Machine, FVector(100, 100, 100));
    USceneComponent* Arm = NewObject<USceneComponent>(Machine, TEXT("arm"));
    Arm->SetupAttachment(Machine->GetRootComponent());
    Arm->RegisterComponent();
    Arm->SetWorldLocation(FVector(0, 0, 300));
    UThermalUseComponent* Own = NewObject<UThermalUseComponent>(Machine);
    Own->Preset = EThermalUsePreset::Custom;
    FThermalUseSpot Motor, Lamp;
    Motor.Name = FName("motor");
    Lamp.Name = FName("lamp");
    Own->Spots = { Motor, Lamp };
    Machine->AddInstanceComponent(Own);
    Own->RegisterComponent();
    TestEqual(TEXT("it starts settled"), RiseOf(Own, TEXT("lamp")), 10.0f);
    Own->bEngineOn = false;
    Own->Advance(3600.0);
    const float Cooled = RiseOf(Own, TEXT("lamp"));
    TestTrue(FString::Printf(TEXT("an hour later it is cooler (%.2f)"), Cooled), Cooled > 1.0f && Cooled < 9.0f);
    Own->bEngineOn = true;
    FThermalUseSpot Pump;
    Pump.Name = FName("pump");
    Own->Spots = { Pump, Lamp };   // as long as before, another name in front
    TestEqual(TEXT("a new name starts settled"), RiseOf(Own, TEXT("pump")), 10.0f);
    TestEqual(TEXT("a name that stays keeps its state"), RiseOf(Own, TEXT("lamp")), Cooled);
    Own->Spots[1].RidesOn = FName("arm");
    Own->Spots[1].Local = FTransform(FVector(0, 0, 5));
    const TArray<FDrawnSpot> OnArm = DrawnOf(Own);
    TestTrue(TEXT("it rides on what it now names, at its new place"), OnArm.Num() == 2 && OnArm[1].World.GetLocation().Equals(FVector(0, 0, 305), 0.01));
    TestEqual(TEXT("...with its state"), RiseOf(Own, TEXT("lamp")), Cooled);
    Own->Spots.RemoveAt(0);
    TestEqual(TEXT("a shorter list keeps it too"), RiseOf(Own, TEXT("lamp")), Cooled);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseLateActorsTest, "RealisticSensors.Thermal.Use.LateActors", TestFlags)
bool FRSThermalUseLateActorsTest::RunTest(const FString& Parameters)
{
    using RsNameTestHelpers::FGameLevel;
    FGameLevel Lv, Other;
    UThermalWorldSubsystem* Thermal = Lv.World->GetSubsystem<UThermalWorldSubsystem>();
    USensorWorldSubsystem* Recorder = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!Thermal || !Recorder) { AddError(TEXT("the subsystems are missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    auto Spawn = [](UWorld* World, std::initializer_list<const TCHAR*> Tags)
    {
        AActor* Actor = World->SpawnActor<AActor>();
        AddBlock(Actor, FVector(450, 180, 150));
        for (const TCHAR* Tag : Tags) { Actor->Tags.Add(FName(Tag)); }   // after the spawn, as a caller does
        return Actor;
    };

    // ---- spawned while the world plays ----
    AActor* Car = Spawn(Lv.World, { TEXT("RS_ThermalUse=Car,speed=40"), TEXT("RS_ThermalSource=60"), TEXT("RS_ThermalOccluder=0.5") });
    TestNull(TEXT("not read within its spawn"), LiveUse(Car));
    Recorder->DispatchPendingRescans();   // what a tick start and every capture do
    UThermalUseComponent* Use = LiveUse(Car);
    if (!TestNotNull(TEXT("the next capture's: the car is in use"), Use)) { return false; }
    TestTrue(TEXT("...as its tag says"), RiseOf(Use, TEXT("tyre_front_left")) == 12.0f);
    UThermalObjectComponent* Object = Car->FindComponentByClass<UThermalObjectComponent>();
    TestTrue(TEXT("its other thermal tags are read too"), Object && Car->FindComponentByClass<UThermalOccluderComponent>());

    // ---- once: what was done to it since stays, and a bad tag is one Error ----
    Use->bEngineOn = false;
    if (Object) { Object->DestroyComponent(); }
    Recorder->DispatchPendingRescans();
    TestTrue(TEXT("it is not read again"), LiveUse(Car) == Use && !Use->bEngineOn && !Car->FindComponentByClass<UThermalObjectComponent>());
    AddExpectedMessage(TEXT("'fast' is not key=value"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    AActor* Bad = Spawn(Lv.World, { TEXT("RS_ThermalUse=Car,fast") });
    Recorder->NotifyActorMutated(Bad);    // set_actor_tags in the tick of the spawn: read there
    Recorder->DispatchPendingRescans();
    TestNull(TEXT("a bad tag makes nothing"), LiveUse(Bad));

    // ---- a component that is there already, made by hand ----
    AActor* Made = Spawn(Lv.World, { TEXT("RS_ThermalUse=Car,speed=110") });
    UThermalUseComponent* Own = NewObject<UThermalUseComponent>(Made);
    Own->SpeedOverride_kmh = 40.0f;
    Made->AddInstanceComponent(Own);
    Own->RegisterComponent();
    Recorder->DispatchPendingRescans();
    TestTrue(TEXT("it is left as it is"), LiveUse(Made) == Own && Own->SpeedOverride_kmh == 40.0f && Own->AppliedTag.IsEmpty());

    // ---- a level streamed in ----
    // NOTE: the broadcast the engine makes at the end of UWorld::AddToWorld, with a second world's level, as in
    // RealisticSensors.ActorNames.SharedNotHeld.StreamedLevel; a real streamed level was run in the engine (RS ADR-0061).
    Other.InitializeForPlay();
    Other.BeginPlay();
    AActor* Loaded = Spawn(Other.World, { TEXT("RS_ThermalUse=Car,speed=40"), TEXT("RS_ThermalSource=60") });
    FWorldDelegates::LevelAddedToWorld.Broadcast(Other.World->PersistentLevel, Other.World);
    Recorder->DispatchPendingRescans();
    TestNull(TEXT("a level of another world is not this one's"), LiveUse(Loaded));
    FWorldDelegates::LevelAddedToWorld.Broadcast(Other.World->PersistentLevel, Lv.World);
    Recorder->DispatchPendingRescans();
    UThermalUseComponent* Streamed = LiveUse(Loaded);
    TestTrue(TEXT("a streamed level's car is in use, its other tags read"), Streamed && Loaded->FindComponentByClass<UThermalObjectComponent>());
    if (Streamed) { Streamed->bEngineOn = false; }
    FWorldDelegates::LevelAddedToWorld.Broadcast(Other.World->PersistentLevel, Lv.World);   // hidden and shown again
    Recorder->DispatchPendingRescans();
    TestTrue(TEXT("shown a second time, it keeps its state"), Streamed && LiveUse(Loaded) == Streamed && !Streamed->bEngineOn);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseRpcTest, "RealisticSensors.Thermal.Use.Rpc", TestFlags)
bool FRSThermalUseRpcTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    UThermalWorldSubsystem* Thermal = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Api || !Thermal) { AddError(TEXT("the subsystems are missing")); return false; }
    AActor* Car = Fx.World->SpawnActor<AActor>();
    AddBlock(Car, FVector(450, 180, 150));
    Car->Tags = { FName("RS_Name:UseRpcCar"), FName("RS_ThermalUse=Car,speed=40") };
    AActor* Plain = Fx.World->SpawnActor<AActor>();
    Plain->Tags = { FName("RS_Name:UseRpcPlain") };
    Thermal->RescanWorldForThermalTags();

    auto Call = [Api](const TCHAR* Params)
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "set_thermal_use", "params": %s})"), Params));
    };
    auto Result = [](const RealisticSensorsTests::FRpcReply& R)
    {
        const TSharedPtr<FJsonObject>* Object = nullptr;
        return R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Object) ? *Object : MakeShared<FJsonObject>().ToSharedPtr();
    };
    auto Number = [&](const TSharedPtr<FJsonObject>& O, const TCHAR* Key) { double V = -999.0; O->TryGetNumberField(Key, V); return V; };
    auto Spot = [&](const TSharedPtr<FJsonObject>& O, const TCHAR* Name)
    {
        const TArray<TSharedPtr<FJsonValue>>* Spots = nullptr;
        if (O->TryGetArrayField(TEXT("spots"), Spots))
        {
            for (const TSharedPtr<FJsonValue>& V : *Spots) { if (V->AsObject()->GetStringField(TEXT("name")) == Name) { return Number(V->AsObject(), TEXT("rise_c")); } }
        }
        return -999.0;
    };
    UThermalUseComponent* Use = LiveUse(Car);
    if (!TestNotNull(TEXT("the car's component"), Use)) { return false; }

    TSharedPtr<FJsonObject> R = Result(Call(TEXT(R"({"actor": "userpccar"})")));
    TestTrue(TEXT("read: the state and each spot"), Number(R, TEXT("speed_kmh")) == 40.0 && Number(R, TEXT("rise")) == 1.0 && Spot(R, TEXT("tyre_rear_left")) == 12.0
        && Spot(R, TEXT("exhaust_tip")) == 30.0);
    TestTrue(TEXT("...changing nothing"), Use->bEngineOn && Use->SpeedOverride_kmh == 40.0f);
    R = Result(Call(TEXT(R"({"actor": "UseRpcCar", "speed_kmh": null, "engine": false, "rise": 0.5})")));
    TestTrue(TEXT("null: the measured speed"), R->HasTypedField<EJson::Boolean>(TEXT("speed_measured")) && R->GetBoolField(TEXT("speed_measured")) && Use->SpeedOverride_kmh < 0.0f);
    TestTrue(TEXT("the engine and the factor"), !Use->bEngineOn && Use->RiseScale == 0.5f);
    TestEqual(TEXT("with the thermal clock standing the rises stay"), Spot(R, TEXT("tyre_rear_left")), 12.0);
    R = Result(Call(TEXT(R"({"actor": "UseRpcCar", "parked_minutes": 5, "rise": 1})")));
    TestTrue(FString::Printf(TEXT("parked: at once (%.2f)"), Spot(R, TEXT("bonnet_rear"))), Spot(R, TEXT("bonnet_rear")) > 15.0);

    using RealisticSensorsTests::FRpcReply;
    TestTrue(TEXT("a parked car does not run"), Call(TEXT(R"({"actor": "UseRpcCar", "parked_minutes": 5, "engine": true})")).ErrorMessage().Contains(TEXT("parked car")));
    TestFalse(TEXT("...and nothing changed"), Use->bEngineOn);
    TestTrue(TEXT("an object without heat from use is refused"), Call(TEXT(R"({"actor": "UseRpcPlain"})")).ErrorMessage().Contains(TEXT("carries no heat from use")));
    TestTrue(TEXT("a name nobody has is refused"), Call(TEXT(R"({"actor": "UseRpcNobody"})")).ErrorMessage().Contains(TEXT("no actor with")));
    TestFalse(TEXT("a speed below 0 is refused"), Call(TEXT(R"({"actor": "UseRpcCar", "speed_kmh": -3})")).ErrorMessage().IsEmpty());
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
