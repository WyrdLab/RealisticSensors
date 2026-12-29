// ThermalUseTests.cpp — heat from use (RS ADR-0061, ADR-0062; Thermal/ThermalUse.h, ThermalUseRecipes.h, UThermalUseComponent,
// set_thermal_use).
//
//   .Curve        the settled rise at the three speeds, between them and beyond.
//   .TimeLaw      a settled start stays; one long step gives what many small ones give, whatever the constants are to one
//                 another (equal, a lag of 0, a warm lag unlike the cool one and the target crossed on the way); the step
//                 agrees with a plain integration; a car that stops has a bonnet that warms for minutes and then cools,
//                 a tyre that fades at its constant, and is as unused after a day.
//   .Tag          the whole grammar; one bad part refuses the tag, with the reason; an unknown recipe names the known ones.
//   .Recipes      the plugin's asset: every figure of Car and ElectricCar, and where they lie on a car that names nothing.
//   .Places       Car on a box: every spot on the vehicle, the front turned by front=, a wheel the model names taken over the
//                 guess, nine wheels at most.
//   .Named        a part the model names: a mesh gives its box, a marker the guessed size with its own turn and scale; two
//                 exhausts are two; words that rule a name out; what is no mesh and no marker; a part that is never guessed.
//   .OnActor      the same from an actor's own components and a mesh's socket, spots in the world, the log line; a camera
//                 called HoodCam is no hood, nor is a hidden mesh.
//   .BoneBox      the part a bone moves: the points that follow it or a bone below it, else those bones, else nothing; never the
//                 bone's own place.
//   .Bones        a bone on an actor: its part is as large as what it moves, turns with it and is not at its hinge; a skeletal
//                 mesh's socket gives the guessed size by its own scale, not by those of the bones above it.
//   .ProjectRecipes  a project's asset beside the plugin's: its recipe of the same name goes first, a new one is known to the
//                 tag; an unknown one is one Error; an edit of the asset is taken; a path that does not load is one Error; an
//                 object without a mesh holds the assets; the editor opens the list of own spots where no recipe is named.
//   .HeatLine     the packed line, read as the shader reads it, against each shape worked out by itself: the largest rise
//                 of the spots at a point, never their sum; a spot for one column alone; the bore of a tyre; the limit.
//   .Groups       240 spots in ten lines that do not lie side by side: at every point the heat is the one of a plain loop over
//                 all of them; every group's ball holds its spots; 24 spots stay one group in their own order.
//   .Picture      a picture as a shape: which way it lies, that only what faces it is warm and only as deep as it reaches,
//                 the mip a far pixel reads, no tile no spot.
//   .Lays         a picture wrapped round a pipe: its place by the length along the surface, only what faces out and lies near
//                 the pipe's radius; one laid on by the mesh's own UVs: its rectangle, its box, its blur.
//   .Wait         the wait at a recording's start: a picture that is there costs none, one that never comes is given up once and told
//                 each time, one that has come since is waited for again (on a real card); without a card nothing is waited for.
//   .Tiles        the picture sheet's book: a texture keeps its tile, a 65th in one capture gets none, a tile is free when
//                 its texture has gone, else the one asked for longest ago goes; what is no 2D texture is refused.
//   .Sheet        ON A REAL CARD ALONE: under -nullrhi, as the fast lane runs, it does nothing and passes. The full lane's C++
//                 run has a card, and stage S19 looks at drawn pictures. It checks: what is drawn into the sheet stays there through the clear a new render target gets
//                 at the next scene render; a render target is read at its full size, never by its stale mips; no texture is
//                 held once the last sensor that draws pictures has stopped.
//   .ShaderNumbers  the numbers ThermalSide.ush states again are the C++ ones.
//   .TableRoom    no value set's line and no library type reaches what heat takes, and a heat line is no value set's.
//   .Rows         a sensor's rows with an object in use beside one that is not: only the first's key changes, a mesh it
//                 gains joins, an object no longer in use reads as before; with more objects than lines the farthest is drawn
//                 unused, and takes a slot only when it is a tenth nearer; an object that gains spots gains lines and keeps
//                 its first; one is drawn whole or not at all; what a frame's metadata names: no picture that is missing, no
//                 2D texture, the sheet itself, laid into an empty rectangle or not ready yet (one Warning each, the last after many
//                 captures), and nothing once the mode is stencil; a recipe of 60 spots has its three lines in the first
//                 picture. Prints beside a car's spots: a line more, and their number and largest share in the metadata.
//   .Component    the tag makes, starts over, leaves alone and removes the component; RS_Thermal= and RS_ThermalUse= do
//                 not read each other; the thermal clock moves the spots, a solve does not; the measured speed, a jump
//                 left out; the stage clear takes it.
//   .FirstState   what the first picture shows: a car that moves is as driven, the thermal clock standing, and not where a
//                 speed or a parking time was given; a change before the first picture starts from the state before it.
//   .Parts        a wheel that is gone takes its spots with it until it is back; a car without a size is looked at once; a
//                 recipe that finds no part is tried again when a component comes; a hand-made list that changes keeps the
//                 state of each name that stays.
//   .LateActors   an actor spawned while the world plays, and one of a streamed level, are read for every thermal tag,
//                 once, and a component that is there already is left alone; the first question for its spots gets them all.
//   .Rpc          set_thermal_use reads, sets, returns to the measured speed, parks, and refuses; it writes a
//                 spot's name in lower case.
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
#include "Camera/CameraComponent.h"
#include "Components/PoseableMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalOccluderComponent.h"
#include "Control/ThermalUseComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Dom/JsonObject.h"
#include "Algo/Count.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkeletalMeshSocket.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshSocket.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Thermal/ThermalBoneBox.h"
#include "Thermal/ThermalPictures.h"
#include "Thermal/ThermalUse.h"
#include "Thermal/ThermalUseRecipes.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using namespace RS::Thermal::Use;
    namespace Branch = RS::Thermal::Branch;

    const FBox CarBox(FVector(-225.0, -90.0, 0.0), FVector(225.0, 90.0, 150.0));

    /** A recipe of the plugin's own asset, whatever a project sets beside it. */
    const FThermalUseRecipe* PluginRecipe(const TCHAR* Name)
    {
        const UThermalUseRecipes* const Asset = LoadObject<UThermalUseRecipes>(nullptr, *UThermalWorldSubsystem::UseRecipePaths().Last().ToString());
        return Asset ? Asset->Find(Name) : nullptr;
    }

    /** The project's asset of recipes, for as long as it lives; without recipes: the plugin's alone. */
    struct FOwnRecipes
    {
        explicit FOwnRecipes(TArray<FThermalUseRecipe> Recipes = {})
            : Restore(GetMutableDefault<UThermalWorldSubsystem>()->UseRecipes, FSoftObjectPath())
        {
            if (Recipes.Num() == 0) { return; }
            Asset.Reset(NewObject<UThermalUseRecipes>());
            Asset->Recipes = MoveTemp(Recipes);
            GetMutableDefault<UThermalWorldSubsystem>()->UseRecipes = FSoftObjectPath(Asset.Get());
        }
        TGuardValue<FSoftObjectPath> Restore;
        TStrongObjectPtr<UThermalUseRecipes> Asset;
    };

    /** A recipe of one part with some spots, all alike: Lamp_1, Lamp_2 and so on. */
    FThermalUseRecipe Lamps(const TCHAR* Name, int32 NumSpots, const TCHAR* Word = nullptr)
    {
        FThermalUseRecipe Recipe;
        Recipe.Name = FName(Name);
        FThermalUsePart& Part = Recipe.Parts.AddDefaulted_GetRef();
        Part.Name = FName("lamps");
        if (Word) { Part.Words = { Word }; Part.bGuess = false; }
        for (int32 i = 1; i <= NumSpots; ++i) { Part.Spots.AddDefaulted_GetRef().Name = FName(*FString::Printf(TEXT("Lamp_%d"), i)); }
        return Recipe;
    }

    /** A recipe of the plugin's on a box. */
    TArray<FThermalUseSpot> PlaceNamed(const TCHAR* Recipe, const FBox& Box = CarBox, EThermalUseFront Front = EThermalUseFront::PlusX,
                                       TConstArrayView<FModelPart> Parts = {}, TArray<FString>* OutPlaces = nullptr)
    {
        TArray<FString> Places;
        const FThermalUseRecipe* const Which = PluginRecipe(Recipe);
        TArray<FThermalUseSpot> Spots;
        if (Which) { Spots = PlaceRecipe(*Which, Box, Front, Parts, Places); }
        if (OutPlaces) { *OutPlaces = Places; }
        return Spots;
    }

    TArray<FThermalUseSpot> CarSpots() { return PlaceNamed(TEXT("Car")); }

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
    const FName Known[] = { FName("Car"), FName("ElectricCar"), FName("Generator") };
    auto Parse = [&](const TCHAR* Text) { return ParseTag(Text, Known, Tag, Error); };
    TestTrue(TEXT("the recipe alone"), Parse(TEXT("Car")));
    TestTrue(TEXT("...engine on, measured speed, not parked"), Tag.Recipe == FName("Car") && Tag.bEngineOn && Tag.Speed_kmh < 0.0f
        && Tag.Parked_min < 0.0f && Tag.Rise == 1.0f && Tag.Front == EThermalUseFront::PlusX);
    TestTrue(TEXT("every key"), Parse(TEXT("electriccar, engine=OFF, speed=0, rise=0.5, front=-Y")));
    TestTrue(TEXT("...as given"), Tag.Recipe.ToString().Equals(TEXT("ElectricCar"), ESearchCase::CaseSensitive) && !Tag.bEngineOn && Tag.Speed_kmh == 0.0f && Tag.Rise == 0.5f
        && Tag.Front == EThermalUseFront::MinusY);
    TestTrue(TEXT("parked"), Parse(TEXT("Car,parked=5")) && !Tag.bEngineOn && Tag.Parked_min == 5.0f);

    const FUseTag Before = Tag;
    for (const TCHAR* Bad : { TEXT(""), TEXT("Lorry"), TEXT("None"), TEXT("Car,"), TEXT("Car,fast"), TEXT("Car,speed="), TEXT("Car,speed=fast"),
        TEXT("Car,speed=-4"), TEXT("Car,speed=1e39"), TEXT("Car,engine=yes"), TEXT("Car,front=x+"), TEXT("Car,speed=40,colour=red"),
        TEXT("Car,speed=40,speed=50"), TEXT("Car,parked=5,engine=on"), TEXT("Car,parked=5,speed=40") })
    {
        Error.Reset();
        TestFalse(FString::Printf(TEXT("'%s' is refused"), Bad), Parse(Bad));
        TestFalse(FString::Printf(TEXT("'%s': with a reason"), Bad), Error.IsEmpty());
    }
    Parse(TEXT("Lorry"));
    TestEqual(TEXT("an unknown recipe names the known ones"), Error, FString(TEXT("'Lorry' is not a recipe (known: Car, ElectricCar, Generator)")));
    TestTrue(TEXT("a refused tag writes nothing"), Tag.Parked_min == Before.Parked_min && Tag.Speed_kmh == Before.Speed_kmh);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseRecipesTest, "RealisticSensors.Thermal.Use.Recipes", TestFlags)
bool FRSThermalUseRecipesTest::RunTest(const FString& Parameters)
{
    // The figures of the asset, as Content/Python/thermal_use_recipes.py makes them; the guide's table and RS ADR-0061 hold them too.
    struct FWant
    {
        const TCHAR* Name;
        float Standing, Town, Motorway;
        bool bEngine;
        float Warm_min, Cool_min, Up_min, Down_min;
        EThermalUseShape Shape;
        float Soft, Hollow;
        FVector At, Half;   // from the nose, the left and the bottom, and half the size: shares of length, width and height
    };
    using EShape = EThermalUseShape;
    const double R = 0.072 * 450.0, W = 0.09 * 180.0;   // a guessed wheel on CarBox, cm
    const FVector Tyre(1.08 * R / 450.0, 1.1 * W / 180.0, 1.08 * R / 150.0), Centre(0.70 * R / 450.0, 2.0 * W / 180.0, 0.70 * R / 150.0);
    const FVector FrontLeft(0.195, 0.09, R / 150.0), RearRight(1.0 - 0.215, 1.0 - 0.09, R / 150.0);
    const FWant Car[] = {
        { TEXT("bonnet"),      12, 5, 3,    true, 10, 60, 2, 2,      EShape::Box, 0.4f, 0,       FVector(0.15, 0.5, 0.62), FVector(0.14, 0.42, 0.24) },
        { TEXT("bonnet_rear"), 24, 10, 6,   true, 10, 60, 2, 2,      EShape::Cylinder, 0.9f, 0,  FVector(0.21, 0.40, 0.60), FVector(0.11, 0.29, 0.50) },
        { TEXT("grille"),      18, 18, 18,  true, 6, 20, 0.5f, 0.5f, EShape::Box, 0.8f, 0,       FVector(0.02, 0.5, 0.43), FVector(0.10, 0.306, 0.132) },
        { TEXT("exhaust_tip"), 25, 30, 50,  true, 4, 8, 0, 0,        EShape::Ellipsoid, 0.7f, 0, FVector(0.995, 0.22, 0.19), FVector(0.045, 0.07, 0.07) },
        { TEXT("underbody"),   25, 25, 25,  true, 4, 10, 0, 0,       EShape::Box, 0.4f, 0,       FVector(0.5, 0.5, 0.12), FVector(0.40, 0.32, 0.08) },
        { TEXT("tyre_front_left"),  0, 12, 22, false, 0, 0, 6, 20,   EShape::Cylinder, 0.06f, 0.60f, FrontLeft, Tyre },
        { TEXT("wheel_front_left"), 0, 25, 15, false, 0, 0, 6, 20,   EShape::Cylinder, 0.5f, 0,  FrontLeft, Centre },
        { TEXT("tyre_rear_right"),  0, 12, 22, false, 0, 0, 6, 20,   EShape::Cylinder, 0.06f, 0.60f, RearRight, Tyre },
        { TEXT("wheel_rear_right"), 0, 25, 15, false, 0, 0, 6, 20,   EShape::Cylinder, 0.5f, 0,  RearRight, Centre } };
    const FWant Electric[] = {
        { TEXT("bonnet"),      2, 1, 1,     true, 10, 60, 2, 2,      EShape::Box, 0.4f, 0,       FVector(0.15, 0.5, 0.62), FVector(0.14, 0.42, 0.24) },
        { TEXT("tyre_front_left"),  0, 12, 22, false, 0, 0, 6, 20,   EShape::Cylinder, 0.06f, 0.60f, FrontLeft, Tyre },
        { TEXT("wheel_front_left"), 0, 10, 6, false, 0, 0, 6, 20,    EShape::Cylinder, 0.5f, 0,  FrontLeft, Centre } };
    auto Check = [&](const TCHAR* Recipe, TConstArrayView<FWant> Wants, const int32 Num)
    {
        const TArray<FThermalUseSpot> Spots = PlaceNamed(Recipe);
        TestEqual(FString::Printf(TEXT("%s: its spots"), Recipe), Spots.Num(), Num);
        for (const FWant& Want : Wants)
        {
            const FThermalUseSpot* const S = Named(Spots, Want.Name);
            const FString What = FString::Printf(TEXT("%s, %s"), Recipe, Want.Name);
            if (!TestNotNull(*What, S)) { continue; }
            TestTrue(What + TEXT(": rises"), S->RiseStanding_C == Want.Standing && S->RiseTown_C == Want.Town && S->RiseMotorway_C == Want.Motorway && S->bNeedsEngine == Want.bEngine);
            TestTrue(What + TEXT(": times"), S->EngineWarm_s == 60 * Want.Warm_min && S->EngineCool_s == 60 * Want.Cool_min && S->LagUp_s == 60 * Want.Up_min && S->LagDown_s == 60 * Want.Down_min);
            TestTrue(What + TEXT(": shape"), S->Shape == Want.Shape && S->SoftEdge == Want.Soft && S->Hollow == Want.Hollow && S->OnlyType.IsNone() && !S->Picture);
            const FVector At(225.0 - Want.At.X * 450.0, -90.0 + Want.At.Y * 180.0, Want.At.Z * 150.0);
            TestTrue(What + FString::Printf(TEXT(": place %s"), *S->Local.GetLocation().ToString()), S->Local.GetLocation().Equals(At, 1e-6));
            const FVector Half = S->Local.GetRotation().RotateVector(S->HalfExtent_cm).GetAbs();
            TestTrue(What + FString::Printf(TEXT(": size %s"), *Half.ToString()), Half.Equals(Want.Half * FVector(450.0, 180.0, 150.0), 1e-6));
        }
    };
    Check(TEXT("Car"), Car, 13);
    Check(TEXT("electriccar"), Electric, 9);
    const FThermalUseRecipe* const Which = PluginRecipe(TEXT("Car"));
    TestTrue(TEXT("its note says where the figures come from, and which are guesses"), Which && Which->Note.Contains(TEXT("arXiv 1804.10805"))
        && Which->Note.Contains(TEXT("SAE 2006-01-1167")) && Which->Note.Contains(TEXT("Placeholders")) && Which->Note.Contains(TEXT("Inferred")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUsePlacesTest, "RealisticSensors.Thermal.Use.Places", TestFlags)
bool FRSThermalUsePlacesTest::RunTest(const FString& Parameters)
{
    TArray<FString> Wheels;
    const TArray<FThermalUseSpot> Car = PlaceNamed(TEXT("Car"), CarBox, EThermalUseFront::PlusX, {}, &Wheels);
    TestEqual(TEXT("bonnet, its rear, grille, exhaust, underbody, four tyres, four wheel centres"), Car.Num(), 13);
    TestTrue(TEXT("each part is told to be a guess, and each wheel"), Wheels.Num() == 8 && !Wheels.ContainsByPredicate([](const FString& S) { return !S.EndsWith(TEXT("guessed")); }));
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
    const TArray<FThermalUseSpot> Turned = PlaceNamed(TEXT("Car"), CarBox.TransformBy(FTransform(Turn)), EThermalUseFront::MinusY);
    for (int32 i = 0; i < Car.Num() && i < Turned.Num(); ++i)
    {
        TestTrue(FString::Printf(TEXT("%s turns with the front"), *Car[i].Name.ToString()),
            Turned[i].Local.GetLocation().Equals(Turn.RotateVector(Car[i].Local.GetLocation()), 0.01)
            && Turned[i].HalfExtent_cm.Equals(Car[i].HalfExtent_cm, 0.01));
    }

    // Wheels the model names: a component with bounds, a bone without; its nut, the four in one mesh and a double are not taken.
    const FModelPart Parts[] = {
        { FName("WheelFL"), TEXT("component"), FVector(150, -70, 35), FVector(35, 12, 35) },
        { FName("WheelNut"), TEXT("component"), FVector(150, 70, 35), FVector(2, 2, 2) },
        { FName("Wheels"), TEXT("component"), FVector(0, 0, 35), FVector(190, 90, 35) },
        { FName("wheel_fl"), TEXT("bone"), FVector(152, -72, 36), FVector::ZeroVector },
        { FName("wheel_rr"), TEXT("bone"), FVector(-140, 72, 30), FVector::ZeroVector } };
    const TArray<FThermalUseSpot> Real = PlaceNamed(TEXT("ElectricCar"), CarBox, EThermalUseFront::PlusX, Parts, &Wheels);
    TestEqual(TEXT("an electric car: a bonnet and eight on its wheels"), Real.Num(), 9);
    TestEqual(TEXT("the component is ridden"), Named(Real, TEXT("tyre_front_left"))->RidesOn, FName("WheelFL"));
    TestTrue(TEXT("...at its place"), At(Real, TEXT("tyre_front_left")).Equals(FVector(150, -70, 35), 0.01));
    TestEqual(TEXT("the bone is ridden"), Named(Real, TEXT("wheel_rear_right"))->RidesOn, FName("wheel_rr"));
    TestTrue(TEXT("the others are guessed"), Named(Real, TEXT("tyre_front_right"))->RidesOn.IsNone()
        && Wheels.ContainsByPredicate([](const FString& S) { return S == TEXT("wheel front_right guessed"); })
        && Wheels.Contains(FString(TEXT("wheel front_left by its name 'WheelFL' (component)"))));

    const FThermalUseRecipe* const Which = PluginRecipe(TEXT("Car"));
    if (!TestNotNull(TEXT("the recipe"), Which)) { return false; }
    auto IsWheelName = [Which](const TCHAR* Name) { return GoesBy(Which->Parts.Last(), Name); };
    TestTrue(TEXT("names that say wheel"), IsWheelName(TEXT("VisWheel_FR")) && IsWheelName(TEXT("tyre01")) && IsWheelName(TEXT("Tire")));
    TestFalse(TEXT("names that only hold it"), IsWheelName(TEXT("SteeringWheel")) || IsWheelName(TEXT("WheelArch_L")) || IsWheelName(TEXT("Body")));

    TArray<FModelPart> Many;   // a road train
    for (int32 i = 0; i < 20; ++i) { Many.Add({ FName("wheel", i + 1), TEXT("bone"), FVector(-900 + 200 * (i / 2), i % 2 ? 100 : -100, 40), FVector::ZeroVector }); }
    TestEqual(TEXT("nine wheels and no more"), PlaceNamed(TEXT("Car"), FBox(FVector(-1000, -125, 0), FVector(1000, 125, 380)), EThermalUseFront::PlusX, Many).Num(), 5 + 2 * MaxWheels);
    TestEqual(TEXT("no box, no spots"), PlaceNamed(TEXT("Car"), FBox(ForceInit)).Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseNamedTest, "RealisticSensors.Thermal.Use.Named", TestFlags)
bool FRSThermalUseNamedTest::RunTest(const FString& Parameters)
{
    // One part of 40 x 20 x 10 cm guessed on CarBox, at its middle, with a spot on its front end, twice as long as the part.
    FThermalUsePart Part;
    Part.Name = FName("hood");
    Part.Words = { TEXT("hood"), TEXT("bonnet") };
    Part.NotWords = { TEXT("camera") };
    Part.GuessHalfSize = FVector(20.0 / 450.0, 10.0 / 180.0, 5.0 / 150.0);
    FThermalUseRecipeSpot& S = Part.Spots.AddDefaulted_GetRef();
    S.Name = FName("warm");
    S.Place = FVector(1, 0, 0);
    S.HalfSize = FVector(2, 1, 1);
    FThermalUseRecipe Recipe;
    Recipe.Parts = { Part };
    TArray<FString> Places;
    auto Place = [&](TConstArrayView<FModelPart> Parts, EThermalUseFront Front = EThermalUseFront::PlusX, const FBox& Box = CarBox) { return PlaceRecipe(Recipe, Box, Front, Parts, Places); };
    auto Is = [&](const FThermalUseSpot& Spot, const FVector& At, const FVector& Half) { return Spot.Local.GetLocation().Equals(At, 1e-6) && Spot.HalfExtent_cm.Equals(Half, 1e-6); };

    TArray<FThermalUseSpot> Spots = Place({});
    TestTrue(TEXT("nothing named: the guess"), Spots.Num() == 1 && Is(Spots[0], FVector(20, 0, 75), FVector(40, 10, 5)) && Spots[0].RidesOn.IsNone() && Places == TArray<FString>{ TEXT("hood guessed") });

    // A mesh: its own box, and a sheet of metal is given some depth.
    Spots = Place({ FModelPart{ FName("SM_Hood"), TEXT("component"), FVector(-150, 0, 90), FVector(50, 70, 0.1) } });
    TestTrue(TEXT("a mesh gives its box"), Spots.Num() == 1 && Is(Spots[0], FVector(-100, 0, 90), FVector(100, 70, MinPartHalf_cm)) && Spots[0].RidesOn == FName("SM_Hood"));
    TestEqual(TEXT("...and is told"), Places[0], FString(TEXT("hood by its name 'SM_Hood' (component)")));

    // A marker: the guessed size at its place, by its own scale and turn.
    const FQuat Left = FRotator(0, -90, 0).Quaternion();
    Spots = Place({ FModelPart{ FName("Bonnet_mark"), TEXT("component"), FVector(-150, 0, 90), FVector::ZeroVector, Left, FVector(3, 1, 2) } });
    TestTrue(TEXT("a marker turned to the left, three times as long and twice as high"), Spots.Num() == 1
        && Is(Spots[0], FVector(-150, -60, 90), FVector(120, 10, 10)) && Spots[0].Local.GetUnitAxis(EAxis::X).Equals(FVector(0, -1, 0), 1e-6));
    // On a model whose front is its -Y an unturned marker looks to -Y, and its scale is along its own axes: the length is its Y.
    const FBox Turned = CarBox.TransformBy(FTransform(FrontRotation(EThermalUseFront::MinusY)));
    Spots = Place({ FModelPart{ FName("hood"), TEXT("socket"), FVector(0, 150, 90), FVector::ZeroVector, FQuat::Identity, FVector(1, 3, 1) } }, EThermalUseFront::MinusY, Turned);
    TestTrue(TEXT("an unturned marker looks along the vehicle's front"), Spots.Num() == 1
        && Is(Spots[0], FVector(0, 90, 90), FVector(120, 10, 5)) && Spots[0].Local.GetUnitAxis(EAxis::X).Equals(FVector(0, -1, 0), 1e-6));

    // A bone whose part is known: the part's own box where it is now, a hood raised by 90 degrees standing up from its hinge.
    FModelPart Hood{ FName("hood_body"), TEXT("bone"), FVector(90, 0, 160), FVector(60, 70, 5), FRotator(90, 0, 0).Quaternion() };
    Spots = Place({ Hood });
    TestTrue(TEXT("a bone's part is as large as what the bone moves, and turned with it"), Spots.Num() == 1 && Is(Spots[0], FVector(90, 0, 220), FVector(120, 70, 5))
        && Spots[0].RidesOn == FName("hood_body") && Places == TArray<FString>{ TEXT("hood by its name 'hood_body' (bone)") });
    // A bone of no known size: the guess, riding on the bone, and never the hinge itself. Whatever else names the part goes before it.
    Hood = FModelPart{ FName("hood_body"), TEXT("bone"), FVector(-60, 0, 95) };
    Hood.bHinge = true;
    Spots = Place({ Hood });
    TestTrue(TEXT("a hinge says what the part rides on, not where it lies"), Spots.Num() == 1 && Is(Spots[0], FVector(20, 0, 75), FVector(40, 10, 5))
        && Spots[0].RidesOn == FName("hood_body") && Places == TArray<FString>{ TEXT("hood guessed, riding on 'hood_body' (bone)") });
    Spots = Place({ Hood, FModelPart{ FName("hood_mark"), TEXT("socket"), FVector(-150, 0, 90) } });
    TestTrue(TEXT("a marker beside a hinge is the part"), Spots.Num() == 1 && Is(Spots[0], FVector(-130, 0, 90), FVector(40, 10, 5)) && Places.Num() == 1);

    // Two are two, by two names; what is ruled out, what is another kind of thing, and a name that comes twice.
    FModelPart Lamp{ FName("HoodLamp"), TEXT("component"), FVector(0, 0, 0) };
    Lamp.bOther = true;
    Spots = Place({ FModelPart{ FName("hood_left"), TEXT("component"), FVector(0, -50, 90) }, FModelPart{ FName("hood_right"), TEXT("bone"), FVector(0, 50, 90) },
        FModelPart{ FName("hood_right"), TEXT("bone"), FVector(0, 50, 200) }, FModelPart{ FName("HoodCamera"), TEXT("component"), FVector(0, 0, 0) }, Lamp,
        FModelPart{ FName("door"), TEXT("bone"), FVector(0, 0, 0) } });
    TestTrue(TEXT("two parts of one kind are two"), Spots.Num() == 2 && Spots[0].Name == FName("warm") && Spots[1].Name == FName("warm_2")
        && Spots[0].Local.GetLocation().Y == -50.0 && Spots[1].Local.GetLocation().Equals(FVector(20, 50, 90), 1e-6) && Places.Num() == 2);

    // A part that is never guessed, and a spot turned within its part: a picture that looks out to the left of an upright box.
    Recipe.Parts[0].bGuess = false;
    TestTrue(TEXT("a part that is not named and not guessed is left out"), Place({}).Num() == 0 && Places == TArray<FString>{ TEXT("hood not named, left out") });
    TestTrue(TEXT("...and one named by a hinge alone"), Place({ Hood }).Num() == 0 && Places == TArray<FString>{ TEXT("hood of no known size, left out") });
    Recipe.Parts[0].bGuess = true;
    Recipe.Parts[0].Spots[0].Place = FVector(0, -1, 0);
    Recipe.Parts[0].Spots[0].HalfSize = FVector(0.5, 0.25, 1);
    Recipe.Parts[0].Spots[0].Turn = FRotationMatrix::MakeFromXY(FVector(-1, 0, 0), FVector(0, 0, -1)).Rotator();
    Spots = Place({});
    TestTrue(FString::Printf(TEXT("its size goes along its own axes (%s)"), *Spots[0].HalfExtent_cm.ToString()), Is(Spots[0], FVector(0, -10, 75), FVector(10, 1.25, 10))
        && Spots[0].Local.GetUnitAxis(EAxis::Z).Equals(FVector(0, -1, 0), 1e-6));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseOnActorTest, "RealisticSensors.Thermal.Use.OnActor", TestFlags)
bool FRSThermalUseOnActorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Thermal = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!TestNotNull(TEXT("the thermal subsystem"), Thermal)) { return false; }

    const FOwnRecipes PluginsAlone;

    // A car that stands turned and away from the origin, with its engine at the back: a marker names the hood there, two name
    // exhausts, a mesh is the grille, and a mesh with a socket, scaled itself, names the underbody. A hidden mesh names nothing,
    // nor does its socket.
    AActor* Car = Fx.World->SpawnActor<AActor>();
    AddBlock(Car, FVector(450, 180, 150));
    const FTransform Pose(FRotator(0, 30, 0), FVector(1000, 2000, 75));
    Car->SetActorTransform(FTransform(Pose.GetRotation(), Pose.GetLocation(), Car->GetActorScale3D()));
    auto AddAt = [&](USceneComponent* Part, const FVector& At, const FRotator& Turn = FRotator::ZeroRotator)
    {
        Part->SetupAttachment(Car->GetRootComponent());
        Part->RegisterComponent();
        Part->SetWorldLocationAndRotation(Pose.TransformPosition(At), Pose.GetRotation() * Turn.Quaternion());
        return Part;
    };
    AddAt(NewObject<USceneComponent>(Car, TEXT("hood")), FVector(-160, 0, 20));
    AddAt(NewObject<USceneComponent>(Car, TEXT("exhaust_left")), FVector(-224, -60, -50));
    AddAt(NewObject<USceneComponent>(Car, TEXT("exhaust_right")), FVector(-224, 60, -50));
    AddAt(NewObject<UCameraComponent>(Car, TEXT("HoodCam")), FVector(100, 0, 100));
    UStaticMeshComponent* Grille = NewObject<UStaticMeshComponent>(Car, TEXT("Front_Grille"));
    Grille->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    AddAt(Grille, FVector(220, 0, -30));
    Grille->SetWorldScale3D(FVector(0.08, 1.0, 0.3));
    UStaticMesh* const Socketed = DuplicateObject<UStaticMesh>(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")), GetTransientPackage());
    UStaticMeshSocket* const Socket = NewObject<UStaticMeshSocket>(Socketed);
    Socket->SocketName = FName("underbody_here");
    Socket->RelativeLocation = FVector(0, 0, -50);
    Socket->RelativeScale = FVector(1, 1, 2);
    Socketed->AddSocket(Socket);
    UStaticMeshComponent* Chassis = NewObject<UStaticMeshComponent>(Car, TEXT("Chassis"));
    Chassis->SetStaticMesh(Socketed);
    AddAt(Chassis, FVector(-50, 0, 0));
    Chassis->SetWorldScale3D(FVector(1.0));
    UStaticMesh* const Spare = DuplicateObject<UStaticMesh>(Socketed, GetTransientPackage());
    Spare->Sockets[0]->SocketName = FName("exhaust_spare");
    UStaticMeshComponent* Hidden = NewObject<UStaticMeshComponent>(Car, TEXT("old_hood"));
    Hidden->SetStaticMesh(Spare);
    Hidden->SetVisibility(false);
    AddAt(Hidden, FVector(100, 0, 20));

    RsNameTestHelpers::FLineCapture Said({ TEXT("hood by its name 'hood' (component)") });
    Car->Tags = { FName("RS_ThermalUse=Car,speed=40") };
    Thermal->RescanActorForThermalTags(Car);
    UThermalUseComponent* Use = LiveUse(Car);
    if (!TestNotNull(TEXT("the car's component"), Use)) { return false; }
    const TArray<FThermalUseReading> Readings = Use->GetSpotRises();
    const TArray<FDrawnSpot> Drawn = Use->DrawnSpots([](FName) { return INDEX_NONE; });
    TestEqual(TEXT("one exhaust more than a car that names nothing"), Drawn.Num(), 14);
    if (Drawn.Num() != 14 || Readings.Num() != 14) { return false; }
    auto At = [&](const TCHAR* Name)
    {
        for (int32 i = 0; i < Readings.Num(); ++i) { if (Readings[i].Name == FName(Name)) { return Pose.InverseTransformPosition(Drawn[i].World.GetLocation()); } }
        return FVector(1e6);
    };
    TestTrue(FString::Printf(TEXT("the bonnet's warmth is at the back (%s)"), *At(TEXT("bonnet")).ToString()), At(TEXT("bonnet")).Equals(FVector(-160, 0, 20), 0.01));
    TestTrue(TEXT("two exhausts, each on its side"), At(TEXT("exhaust_tip")).Equals(FVector(-224, -60, -50), 0.01) && At(TEXT("exhaust_tip_2")).Equals(FVector(-224, 60, -50), 0.01));
    TestTrue(FString::Printf(TEXT("the grille is the mesh (%s)"), *At(TEXT("grille")).ToString()), At(TEXT("grille")).Equals(FVector(220, 0, -30), 0.01));
    TestTrue(FString::Printf(TEXT("the underbody is at the socket (%s)"), *At(TEXT("underbody")).ToString()), At(TEXT("underbody")).Equals(FVector(-50, 0, -50), 0.01));
    for (int32 i = 0; i < Readings.Num(); ++i)
    {
        if (Readings[i].Name != FName("underbody")) { continue; }
        TestTrue(FString::Printf(TEXT("...twice as high, by the socket's own scale (%s)"), *Drawn[i].HalfExtent_cm.ToString()),
            FMath::IsNearlyEqual(Drawn[i].HalfExtent_cm.Z, 2.0 * 0.08 * 150.0, 0.01));
    }
    const FString Line = Said.Lines.Num() == 1 ? Said.Lines[0] : FString();
    TestTrue(FString::Printf(TEXT("one line tells where each was found: %s"), *Line), Line.Contains(TEXT("grille by its name 'Front_Grille' (component)"))
        && Line.Contains(TEXT("exhaust by its name 'exhaust_right' (component)")) && Line.Contains(TEXT("underbody by its name 'underbody_here' (socket)"))
        && Line.Contains(TEXT("wheel rear_left guessed")) && !Line.Contains(TEXT("HoodCam")) && !Line.Contains(TEXT("old_hood")) && !Line.Contains(TEXT("exhaust_spare")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseBoneBoxTest, "RealisticSensors.Thermal.Use.BoneBox", TestFlags)
bool FRSThermalUseBoneBoxTest::RunTest(const FString& Parameters)
{
    // A car's skin of six points: root, a hood on its hinge with two bones that crumple it, a trunk lid.
    enum { Root, Hood, CrumpleL, CrumpleR, Trunk };
    const int32 Parents[] = { INDEX_NONE, Root, Hood, Hood, Root };
    const FVector Places[] = { FVector::ZeroVector, FVector(90, 0, 100), FVector(180, -60, 90), FVector(150, 60, 92), FVector(-170, 0, 105) };
    struct FPoint { FVector At; int32 A, B; double ShareOfA; };
    const FPoint Points[] = {
        { FVector(95, -70, 98), Hood, Root, 1.0 }, { FVector(230, 70, 80), CrumpleR, Root, 0.6 }, { FVector(200, 0, 88), Hood, CrumpleL, 0.3 },
        { FVector(240, 0, 60), Hood, Root, 0.4 },   // the bumper's edge, which follows the hood a little
        { FVector(-200, 0, 100), Trunk, Root, 1.0 }, { FVector(0, 0, 150), Root, Hood, 1.0 } };
    auto BoxOf = [&](const int32 Bone, const int32 Num)
    {
        return BoxOfBone(Bone, Parents, Places, Num, [&](const int32 i) { return Points[i].At; },
            [&](const int32 i, const TBitArray<>& On) { return (On[Points[i].A] ? Points[i].ShareOfA : 0.0) + (On[Points[i].B] ? 1.0 - Points[i].ShareOfA : 0.0); });
    };
    const FBoneBox BySkin = BoxOf(Hood, UE_ARRAY_COUNT(Points)), ByBones = BoxOf(Hood, 0);
    TestTrue(FString::Printf(TEXT("what follows the hood or a bone below it by half: %s"), *BySkin.Box.ToString()), BySkin.bByVertices
        && BySkin.Box.Min.Equals(FVector(95, -70, 80)) && BySkin.Box.Max.Equals(FVector(230, 70, 98)));
    TestTrue(FString::Printf(TEXT("with no vertex to read, what the bones below it span, without the hinge: %s"), *ByBones.Box.ToString()), !ByBones.bByVertices
        && ByBones.Box.Min.Equals(FVector(150, -60, 90)) && ByBones.Box.Max.Equals(FVector(180, 60, 92)));
    TestFalse(TEXT("a bone with none below it has no size then"), BoxOf(Trunk, 0).Box.IsValid != 0);
    TestFalse(TEXT("nor one the mesh does not have"), BoxOf(INDEX_NONE, UE_ARRAY_COUNT(Points)).Box.IsValid != 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseBonesTest, "RealisticSensors.Thermal.Use.Bones", TestFlags)
bool FRSThermalUseBonesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Thermal = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    USkeletalMesh* const Figure = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/Tutorial/SubEditors/TutorialAssets/Character/TutorialTPP.TutorialTPP"));
    if (!Thermal || !Figure) { AddError(TEXT("the subsystem or the engine's figure is missing")); return false; }
    const FOwnRecipes Own({ Lamps(TEXT("ByBone"), 1, TEXT("hand_l")), Lamps(TEXT("BySocket"), 1, TEXT("lamp_here")) });
    for (FThermalUseRecipe& Recipe : Own.Asset->Recipes) { Recipe.Parts[0].GuessHalfSize = FVector(0.1); Recipe.Parts[0].NotWords = { TEXT("ik_") }; }
    const FVector Guess = 0.1 * Figure->GetImportedBounds().GetBox().GetSize();
    const FBoneBox Hand = BoxOfBone(*Figure, TEXT("hand_l"));
    const FVector Wrist = Figure->GetComposedRefPoseMatrix(FName("hand_l")).GetOrigin(), InHand = Hand.Box.GetCenter();
    // The figure stands with its arms down, a little out: its hand hangs below and beyond the wrist.
    if (!TestTrue(FString::Printf(TEXT("precondition: the skin shows a hand of %s round %s, its wrist at %s"), *Hand.Box.GetSize().ToString(), *InHand.ToString(), *Wrist.ToString()),
        Hand.bByVertices && Hand.Box.GetSize().GetMax() > 10.0 && Hand.Box.GetSize().GetMax() < 40.0 && FVector::Dist(InHand, Wrist) > 4.0)) { return false; }
    USkeletalMeshSocket* const Socket = NewObject<USkeletalMeshSocket>(Figure);
    Socket->SocketName = FName("lamp_here");
    Socket->BoneName = FName("hand_r");
    Socket->RelativeScale = FVector(1, 3, 1);
    TArray<TObjectPtr<USkeletalMeshSocket>>& Sockets = Figure->GetMeshOnlySocketList();
    Sockets.Add(Socket);
    Figure->RebuildSocketMap();

    struct FGot { FVector Half = FVector(-1.0), At = FVector(1e6), Along = FVector::ZeroVector; };
    auto Laid = [&](const TCHAR* Recipe, const double RootScale, const double HandScale, const FRotator& HandTurn = FRotator::ZeroRotator)
    {
        AActor* Actor = Fx.World->SpawnActor<AActor>();
        UPoseableMeshComponent* Mesh = NewObject<UPoseableMeshComponent>(Actor);
        Mesh->SetSkinnedAssetAndUpdate(Figure);
        Actor->SetRootComponent(Mesh);
        Actor->AddInstanceComponent(Mesh);
        Mesh->RegisterComponent();
        auto Scale = [Mesh](const FName Bone, const double By)
        {
            Mesh->BoneSpaceTransforms[Mesh->GetBoneIndex(Bone)].SetScale3D(FVector(By));
        };
        Scale(Mesh->GetBoneName(0), RootScale);
        Scale(TEXT("hand_l"), HandScale);
        FTransform& Its = Mesh->BoneSpaceTransforms[Mesh->GetBoneIndex(TEXT("hand_l"))];
        Its.SetRotation(Its.GetRotation() * HandTurn.Quaternion());
        Mesh->MarkRefreshTransformDirty();
        Mesh->RefreshBoneTransforms();
        const double Hand = Mesh->GetSocketTransform(TEXT("hand_l"), RTS_Component).GetScale3D().X;
        TestTrue(FString::Printf(TEXT("precondition: a hand has the scale of all bones above it (%.2f)"), Hand), FMath::IsNearlyEqual(Hand, RootScale * HandScale, 0.01 * RootScale));
        Actor->Tags = { FName(*FString::Printf(TEXT("RS_ThermalUse=%s"), Recipe)) };
        Thermal->RescanActorForThermalTags(Actor);
        const TArray<FDrawnSpot> Drawn = LiveUse(Actor)->DrawnSpots([](FName) { return INDEX_NONE; });
        return Drawn.Num() == 1 ? FGot{ Drawn[0].HalfExtent_cm, Drawn[0].World.GetLocation(), Drawn[0].World.GetUnitAxis(EAxis::X) } : FGot();
    };
    auto Is = [this](const TCHAR* What, const FVector& Got, const FVector& Want) { TestTrue(FString::Printf(TEXT("%s: %s, wanted %s"), What, *Got.ToString(), *Want.ToString()), Got.Equals(Want, 0.001 * Want.GetMax())); };
    const FGot Plain = Laid(TEXT("ByBone"), 1.0, 1.0);
    Is(TEXT("a bone: as large as what it moves"), Plain.Half, Hand.Box.GetExtent());
    Is(TEXT("...round that part's middle, not the bone"), Plain.At, InHand);
    Is(TEXT("...as much larger as the bone makes it"), Laid(TEXT("ByBone"), 1.0, 2.0).Half, 2.0 * Hand.Box.GetExtent());
    Is(TEXT("...or the bones above it: the whole skin grows with those"), Laid(TEXT("ByBone"), 100.0, 1.0).Half, 100.0 * Hand.Box.GetExtent());
    // A hand turned about a wrist takes the part's middle round with it.
    const FGot Turned = Laid(TEXT("ByBone"), 1.0, 1.0, FRotator(0, 180, 0));
    TestTrue(FString::Printf(TEXT("a bone that turns takes its part along: %s, from %s"), *Turned.At.ToString(), *Plain.At.ToString()),
        FMath::IsNearlyEqual(FVector::Dist(Turned.At, Wrist), FVector::Dist(InHand, Wrist), 0.01) && FVector::Dist(Turned.At, Plain.At) > 4.0
        && FVector::DotProduct(Turned.Along, Plain.Along) < 0.0 && Turned.Half.Equals(Plain.Half, 0.01));
    Is(TEXT("a skeletal mesh's socket: by its own scale alone, not the root's"), Laid(TEXT("BySocket"), 100.0, 1.0).Half, Guess * FVector(1, 3, 1));
    Sockets.Remove(Socket);
    Figure->RebuildSocketMap();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseProjectRecipesTest, "RealisticSensors.Thermal.Use.ProjectRecipes", TestFlags)
bool FRSThermalUseProjectRecipesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Thermal = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    UThermalWorldSubsystem* const Settings = GetMutableDefault<UThermalWorldSubsystem>();
    if (!TestNotNull(TEXT("the thermal subsystem"), Thermal)) { return false; }
    TGuardValue<FSoftObjectPath> Restore(Settings->UseRecipes, FSoftObjectPath());
    TestTrue(TEXT("the plugin's alone"), UThermalWorldSubsystem::UseRecipeNames() == TArray<FName>{ FName("Car"), FName("ElectricCar") });

    // The project's own: another Car, of one lamp, and a generator.
    const TStrongObjectPtr<UThermalUseRecipes> Own(NewObject<UThermalUseRecipes>(GetTransientPackage(), TEXT("DA_TestUseRecipes")));
    auto Lamp = [](const TCHAR* Name, float Rise_C)
    {
        FThermalUseRecipe Recipe;
        Recipe.Name = FName(Name);
        FThermalUseRecipeSpot& Spot = Recipe.Parts.AddDefaulted_GetRef().Spots.AddDefaulted_GetRef();
        Spot.Name = FName("lamp");
        Spot.RiseStanding_C = Rise_C;
        return Recipe;
    };
    Own->Recipes = { Lamp(TEXT("Generator"), 30.0f), Lamp(TEXT("Car"), 40.0f) };
    Settings->UseRecipes = FSoftObjectPath(Own.Get());
    TestTrue(TEXT("a project's recipe comes beside them"), UThermalWorldSubsystem::UseRecipeNames() == TArray<FName>{ FName("Car"), FName("ElectricCar"), FName("Generator") });
    TestTrue(TEXT("one of the plugin's name takes its place"), UThermalWorldSubsystem::FindUseRecipe(UThermalWorldSubsystem::LoadUseRecipes(), TEXT("Car")) == &Own->Recipes[1]);
    TestTrue(TEXT("the others stay"), UThermalWorldSubsystem::FindUseRecipe(UThermalWorldSubsystem::LoadUseRecipes(), TEXT("ElectricCar")) != nullptr
        && !UThermalWorldSubsystem::FindUseRecipe(UThermalWorldSubsystem::LoadUseRecipes(), NAME_None));

    AActor* Machine = Fx.World->SpawnActor<AActor>();
    AddBlock(Machine, FVector(100, 100, 100));
    Machine->Tags = { FName("RS_ThermalUse=generator,speed=0") };
    TestTrue(TEXT("the tag knows it"), Thermal->RescanActorForThermalTags(Machine));
    UThermalUseComponent* Use = LiveUse(Machine);
    if (!TestNotNull(TEXT("its component"), Use)) { return false; }
    TestEqual(TEXT("it is as warm as the asset says"), RiseOf(Use, TEXT("lamp")), 30.0f);

    Own->Recipes[0].Parts[0].Spots[0].RiseStanding_C = 33.0f;
    Own->PostEditChange();
    TestEqual(TEXT("an edit of the asset is taken"), RiseOf(Use, TEXT("lamp")), 33.0f);

    // A name nobody knows.
    AddExpectedMessagePlain(TEXT("'Lorry' is not a recipe (known: Car, ElectricCar, Generator); the tag is refused"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("there is no recipe 'Lorry' (known: Car, ElectricCar, Generator)"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    AActor* Other = Fx.World->SpawnActor<AActor>();
    AddBlock(Other, FVector(100, 100, 100));
    Other->Tags = { FName("RS_ThermalUse=Lorry") };
    TestFalse(TEXT("a tag that asks for it is refused"), Thermal->RescanActorForThermalTags(Other));
    UThermalUseComponent* ByHand = NewObject<UThermalUseComponent>(Other);
    ByHand->Recipe = FName("Lorry");
    ByHand->RegisterComponent();
    for (int32 i = 0; i < 3; ++i) { TestEqual(TEXT("a component that asks for it draws nothing"), ByHand->GetSpotRises().Num(), 0); }

    // A path that leads nowhere: one Error, and the plugin's own are there.
    AddExpectedMessage(TEXT("does not load as an asset of recipes"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    Settings->UseRecipes = FSoftObjectPath(FString::Printf(TEXT("/Game/DA_NoSuchUseRecipes_%s.X"), *FGuid::NewGuid().ToString()));
    for (int32 i = 0; i < 3; ++i) { TestEqual(TEXT("the plugin's are known still"), UThermalWorldSubsystem::UseRecipeNames().Num(), 2); }

    // An object with nothing to place a recipe on holds the assets from the first time it is asked: no disk at the next.
    AddExpectedMessage(TEXT("no visible mesh to place its spots on"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AActor* Bare = Fx.World->SpawnActor<AActor>();
    UThermalUseComponent* Waiting = NewObject<UThermalUseComponent>(Bare);
    Waiting->Recipe = FName("Lamps");
    Bare->AddInstanceComponent(Waiting);
    Waiting->RegisterComponent();
    TWeakObjectPtr<UThermalUseRecipes> Loaded;
    {
        const FOwnRecipes Passing({ Lamps(TEXT("Lamps"), 2) });
        Loaded = Passing.Asset.Get();
        TestEqual(TEXT("it has no spots yet"), Waiting->NumSpots(), 0);
    }
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
    TestTrue(TEXT("it holds the asset"), Loaded.IsValid());
    AddBlock(Bare, FVector(100, 100, 100));
    TestEqual(TEXT("...and is placed by it once it has a mesh"), Waiting->NumSpots(), 2);

    // Spots of its own are open in the editor where no recipe is named, and there alone.
    const FProperty* const Spots = UThermalUseComponent::StaticClass()->FindPropertyByName(TEXT("Spots"));
    const FProperty* const Front = UThermalUseComponent::StaticClass()->FindPropertyByName(TEXT("Front"));
    TestTrue(TEXT("with a recipe the list is closed"), !Waiting->CanEditChange(Spots) && Waiting->CanEditChange(Front));
    Waiting->Recipe = NAME_None;
    TestTrue(TEXT("without one it is open"), Waiting->CanEditChange(Spots));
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseLaysTest, "RealisticSensors.Thermal.Use.Lays", TestFlags)
bool FRSThermalUseLaysTest::RunTest(const FString& Parameters)
{
    int32 Tile = INDEX_NONE;
    FVector2f UV(-1.0f);
    float Mip = -1.0f;
    auto Ramp = [&](int32 InTile, FVector2f InUV, float InMip) { Tile = InTile; UV = InUV; Mip = InMip; return InUV.X; };

    // ---- wrapped round an upright pipe of 7 cm radius: a picture 20 cm wide along the surface and 30 high, looking to +X ----
    const FVector Origin(5000.0, 300.0, 100.0);
    const FQuat Upright = FRotationMatrix::MakeFromXY(FVector(0, -1, 0), FVector(0, 0, -1)).ToQuat();
    TArray<FDrawnSpot> Spots = { FDrawnSpot{ FTransform(Upright, Origin), FVector(10, 15, 7), EThermalUseShape::Picture, 0.5f, 0.0f, 10.0f, INDEX_NONE, nullptr, 63 } };
    Spots[0].Lay = EThermalPictureLay::Wrapped;
    const FHeatLines Pipe(Spots, Origin);
    // A point so many cm along the surface to the picture's right, up, and out from the axis, by its own normal or another.
    auto At = [&](double Along, double Up, double Radius = 7.0, double Turned = 0.0, float Pixel_cm = 0.0f)
    {
        Tile = INDEX_NONE;
        const double a = Along / 7.0;
        const FVector Out(FMath::Cos(a), -FMath::Sin(a), 0), Normal(FMath::Cos(a + Turned), -FMath::Sin(a + Turned), 0);
        return Pipe.At(FSurfacePoint{ FVector3f(Origin + Out * Radius + FVector(0, 0, Up)), FVector3f(Normal), Pixel_cm, 0 }, Ramp);
    };
    for (const double Along : { 0.0, 5.0, -5.0, 9.0, -9.0 })   // 9 cm lie at 74 degrees round: 6.7 cm across
    {
        const float Rise = At(Along, 0.0), Want = static_cast<float>(0.5 + Along / 20.0);
        TestTrue(FString::Printf(TEXT("%.0f cm along the surface reads the picture at %.3f (%.3f)"), Along, Want, UV.X),
            FMath::IsNearlyEqual(UV.X, Want, 1e-3f) && FMath::IsNearlyEqual(Rise, 10.0f * Want, 0.02f) && Tile == 63);
    }
    At(0.0, 7.5);
    TestTrue(TEXT("up is up"), FMath::IsNearlyEqual(UV.Y, 0.25f, 1e-3f));
    TestTrue(TEXT("nothing beside, above, or on the far side"), At(10.2, 0) == 0.0f && At(0, 15.2) == 0.0f && At(PI * 7.0, 0) == 0.0f && Tile == INDEX_NONE);
    TestTrue(TEXT("full to a quarter off its radius, both ways"), FMath::IsNearlyEqual(At(0, 0, 7.0 * 1.24), 5.0f, 0.01f) && FMath::IsNearlyEqual(At(0, 0, 7.0 * 0.76), 5.0f, 0.01f));
    const float FarOff = At(0, 0, 7.0 * 1.375);
    TestTrue(FString::Printf(TEXT("half as warm three eighths off (%.3f)"), FarOff), FMath::IsNearlyEqual(FarOff, 2.5f, 0.02f));
    TestTrue(TEXT("nothing half its radius off"), At(0, 0, 7.0 * 1.51) == 0.0f && At(0, 0, 7.0 * 0.49) == 0.0f);
    TestTrue(TEXT("the inside of the pipe is cold"), At(0, 0, 7.0, PI) == 0.0f);
    const float Grazing = At(5.0, 0, 7.0, FMath::Acos(0.15));
    TestTrue(FString::Printf(TEXT("half as warm near edge-on to its own outside (%.3f)"), Grazing), FMath::IsNearlyEqual(Grazing, 3.75f, 0.03f));
    At(0, 0, 7.0, 0.0, 4.0f * 20.0f / 256.0f);
    TestTrue(FString::Printf(TEXT("a pixel over four texels reads the second mip (%.3f)"), Mip), FMath::IsNearlyEqual(Mip, 2.0f, 0.001f));
    // What a wrapped picture reaches farthest is what a group's ball holds: 24 more spots far off make two groups.
    TArray<FDrawnSpot> Many = Spots;
    for (int32 i = 0; i < 24; ++i) { Many.Add(FDrawnSpot{ FTransform(Origin + FVector(0, 2000 + 50 * i, 0)), FVector(10.0), EThermalUseShape::Box, 0.5f, 0.0f, 1.0f }); }
    const FHeatLines Grouped(Many, Origin, { 4095, 4090 });
    const FVector Far = Origin + FVector(7.0 * 1.2, 0, 14.5);
    TestTrue(TEXT("its group's ball holds all it reaches"), Grouped.At(FSurfacePoint{ FVector3f(Far), FVector3f(1, 0, 0), 0.0f, 0 }, Ramp) > 4.9f);

    // ---- by the mesh's own texture layout: the rectangle (0.25, 0.5) to (0.75, 1) of it, in a box of 40 cm ----
    Spots[0] = FDrawnSpot{ FTransform(FRotator(20, 30, 40), Origin), FVector(20.0), EThermalUseShape::Picture, 0.0f, 0.0f, 10.0f, INDEX_NONE, nullptr, 5 };
    Spots[0].Lay = EThermalPictureLay::ByTexture;
    Spots[0].LayoutFrom = FVector2D(0.25, 0.5);
    Spots[0].LayoutTo = FVector2D(0.75, 1.0);
    const FHeatLines Mesh(Spots, Origin + FVector(3, -4, 5));   // the line's own origin is the actor's, not the spot's
    auto On = [&](FVector2f MeshUV, const FVector& Off = FVector::ZeroVector, float Texels = 0.0f, float Below = -1.0f)
    {
        Tile = INDEX_NONE;
        FSurfacePoint P{ FVector3f(Spots[0].World.TransformPosition(Off)), FVector3f(0, 0, -1), 1000.0f, 0 };
        P.UV = MeshUV;
        P.UVBeside = FVector2f(Texels / 256.0f * 0.5f, 0.0f);
        P.UVBelow = FVector2f(0.0f, (Below < 0.0f ? Texels : Below) / 256.0f * 0.5f);
        return Mesh.At(P, Ramp);
    };
    TestTrue(FString::Printf(TEXT("the middle of the rectangle is the picture's (%s)"), *UV.ToString()), FMath::IsNearlyEqual(On(FVector2f(0.5f, 0.75f)), 5.0f, 0.01f) && UV.Equals(FVector2f(0.5f), 1e-3f) && Tile == 5);
    On(FVector2f(0.7f, 0.55f));
    TestTrue(TEXT("...and its corners are the picture's"), UV.Equals(FVector2f(0.9f, 0.1f), 1e-3f));
    TestTrue(TEXT("a layout that repeats repeats it"), FMath::IsNearlyEqual(On(FVector2f(3.5f, -0.25f)), 5.0f, 0.01f));
    TestTrue(TEXT("nothing outside the rectangle"), On(FVector2f(0.2f, 0.75f)) == 0.0f && On(FVector2f(0.5f, 0.45f)) == 0.0f && Tile == INDEX_NONE);
    for (int32 Axis = 0; Axis < 3; ++Axis)
    {
        for (const double Side : { -1.0, 1.0 })
        {
            FVector Off = FVector::ZeroVector;
            Off[Axis] = Side * 19.9;
            const float In = On(FVector2f(0.5f, 0.75f), Off);
            Off[Axis] = Side * 20.1;
            TestTrue(FString::Printf(TEXT("its box ends it along %d, side %.0f"), Axis, Side), FMath::IsNearlyEqual(In, 5.0f, 0.01f) && On(FVector2f(0.5f, 0.75f), Off) == 0.0f);
        }
    }
    On(FVector2f(0.5f, 0.75f), FVector::ZeroVector, 4.0f);
    TestTrue(FString::Printf(TEXT("its blur is the layout's own: four texels a pixel, the second mip (%.3f)"), Mip), FMath::IsNearlyEqual(Mip, 2.0f, 0.001f));
    On(FVector2f(0.5f, 0.75f), FVector::ZeroVector, 200.0f, 1.0f);
    TestTrue(FString::Printf(TEXT("...held at four times the finer way (%.3f)"), Mip), FMath::IsNearlyEqual(Mip, 2.0f, 0.001f));
    Spots[0].LayoutTo.X = 0.25;
    TestEqual(TEXT("an empty rectangle is left out"), FHeatLines(Spots, Origin).Lines[0].V[0], 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalUseWaitTest, "RealisticSensors.Thermal.Use.Wait", TestFlags)
bool FRSThermalUseWaitTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal::Pictures;
    UTexture2D* const There = LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture"));
    const TStrongObjectPtr<UTexture2D> Never(NewObject<UTexture2D>());   // it has no texels and no resource
    const TStrongObjectPtr<UTextureCube> Cube(NewObject<UTextureCube>());
    if (!TestNotNull(TEXT("a texture of the engine's"), There)) { return false; }
    TestEqual(TEXT("none given and one that is no picture are not waited for"), WaitFor({ nullptr, Cube.Get() }).Num(), 0);
    double Waited_s = 0.0;
    auto Wait = [&Waited_s](std::initializer_list<UTexture*> Which, const double Deadline_s)
    {
        const double Start_s = FPlatformTime::Seconds();
        TArray<UTexture*> Missing = WaitFor(Which, Deadline_s);
        Waited_s = FPlatformTime::Seconds() - Start_s;
        return Missing;
    };
    if (!FApp::CanEverRender())   // no texture is ever on a card
    {
        TestTrue(TEXT("where nothing can be rendered nothing is waited for, and nothing is missing"), Wait({ Never.Get(), There }, 5.0).Num() == 0 && Waited_s < 1.0);
        return true;
    }
    TestEqual(TEXT("one that is there"), WaitFor({ There }).Num(), 0);
    TestTrue(TEXT("one that never comes is given up at the deadline"), Wait({ Never.Get(), There }, 0.2) == TArray<UTexture*>{ Never.Get() } && Waited_s >= 0.2 && Waited_s < 3.0);
    TestTrue(TEXT("...and not waited for again, but told"), Wait({ Never.Get(), There }, 5.0) == TArray<UTexture*>{ Never.Get() } && Waited_s < 1.0);

    // One that comes after it was given up on, is seen by a capture, and is made again: it is waited for as at first.
    const TStrongObjectPtr<UTexture2D> Slow(UTexture2D::CreateTransient(8, 8, PF_G8));   // no resource before UpdateResource
    TestTrue(TEXT("a slow one is given up"), Wait({ Slow.Get() }, 0.1).Num() == 1 && Book().GivenUp.Contains(Slow.Get()));
    Slow->UpdateResource();
    FlushRenderingCommands();
    Book().BeginCapture();
    TArray<FTileDraw> Draws;
    ENoTile Why = ENoTile::NotReady;
    TestTrue(TEXT("a capture draws it once it is there"), TileToDraw(Slow.Get(), nullptr, Draws, Why) != INDEX_NONE && !Book().GivenUp.Contains(Slow.Get()));
    Slow->ReleaseResource();
    TestTrue(TEXT("gone again, it is waited for again"), Wait({ Slow.Get() }, 0.3).Num() == 1 && Waited_s >= 0.3);
    SetUsesPictures(*Slow, true);
    SetUsesPictures(*Slow, false);   // the tile is free again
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
        FString::Printf(TEXT("static const int HeatPrintTexel = %d;"), PrintTexel),
        FString::Printf(TEXT("static const float HeatPrintDepthEdge = %.1f;"), PrintDepthEdge),
        FString::Printf(TEXT("static const float HeatPrintLongest = %.1f;"), PrintLongest),
        FString::Printf(TEXT("static const int HeatShapeNumbers = %d;"), ShapeNumbers),
        FString::Printf(TEXT("static const float HeatPictureFacing = %.1f;"), PictureFacing),
        FString::Printf(TEXT("static const float HeatWrapReach = %.1f;"), WrapReach),
        FString::Printf(TEXT("static const float HeatLayoutSteps = %.1f;"), LayoutSteps),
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
    TestTrue(TEXT("and no heat line is, nor one of the neighbours'"), !Read.Contains(true) || Read.FindLast(true) < FirstMirrorLine);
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
            Use->Recipe = NAME_None;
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

    // ---- a recipe of more spots than a line holds, which nothing placed before the sensor asks ----
    {
        const FOwnRecipes Own({ Lamps(TEXT("Many"), 60) });
        AActor* Late = Spawn(TEXT("RS_ThermalUse=Many"), 3000);
        Thermal->RescanActorForThermalTags(Late);
        AActor* Tagged = Spawn(TEXT("RS_ThermalUse=Car"), 3500);
        Thermal->RescanActorForThermalTags(Tagged);
        Picture();
        TestEqual(TEXT("60 spots have three lines in the first picture"), LinesOf(Late).Num(), 3);
        TArray<FThermalUseRecord> OfLate;
        T->RecordHeatFromUse(OfLate);
        TestTrue(TEXT("...as many as the frame says"), OfLate.Num() == 2 && OfLate[0].NumSpots == 60);
        Tagged->Tags = { FName("RS_ThermalUse=Many") };
        Thermal->RescanActorForThermalTags(Tagged);
        Picture();
        TestEqual(TEXT("so has one that gets another tag"), LinesOf(Tagged).Num(), 3);
        Late->Destroy();
        Tagged->Destroy();
        Picture();
    }

    // ---- what a frame names of an object with pictures ----
    AActor* Door = Spawn(nullptr, 3000);
    Hand(Door, 7);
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
    FThermalUseSpot& Nowhere = Pictured->Spots[6];   // a good picture, and no place for it
    Nowhere.Name = FName("nowhere");
    Nowhere.Shape = EThermalUseShape::Picture;
    Nowhere.Picture = LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture"));
    Nowhere.PictureLay = EThermalPictureLay::ByTexture;
    Nowhere.LayoutFrom = FVector2D(0.5, 0.0);
    Nowhere.LayoutTo = FVector2D(0.5, 1.0);
    Picture();
    AddExpectedMessage(TEXT("into a rectangle that holds nothing"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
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

    // Prints (RS ADR-0063) on a car: a line of their own, and what a frame says of them.
    AActor* const Touched = Spawn(TEXT("RS_ThermalUse=Car"), 4000);
    Thermal->RescanActorForThermalTags(Touched);
    Picture();
    TestEqual(TEXT("a car has one line"), LinesOf(Touched).Num(), 1);
    const int32 FirstLine = LinesOf(Touched)[0];
    FThermalPrint Hand1;
    Hand1.Position = Touched->GetActorLocation() + FVector(0, 0, 75);
    Hand1.Material = FName("Glass");
    FThermalPrintResult Print;
    FString Why;
    TestTrue(TEXT("a print on it"), Thermal->AddThermalPrint(Touched, Hand1, Print, Why));
    Hand1.Ago_s = 600.0f;
    Thermal->AddThermalPrint(Touched, Hand1, Print, Why);
    Picture();
    TestTrue(TEXT("the car has a second line for them, and keeps its first"), LinesOf(Touched).Num() == 2 && LinesOf(Touched)[0] == FirstLine);
    auto Frame = [&](const AActor* Actor)
    {
        TArray<FDrawnSpot> Drawn = Actor->FindComponentByClass<UThermalUseComponent>()->DrawnSpots([](FName) { return INDEX_NONE; });
        TArray<RS::Thermal::Pictures::FTileDraw> Draws;
        T->PlaceBranchPictures(T->BranchHeatSlots[T->BranchHeatSlotOf(*Actor)], Drawn, Draws);
        TArray<FThermalUseRecord> Records;
        T->RecordHeatFromUse(Records);
        const FThermalUseRecord* const Found = Records.FindByPredicate([&](const FThermalUseRecord& R) { return R.Actor == FRsNameRegistry::NameForLookup(Actor); });
        return Found ? *Found : FThermalUseRecord();
    };
    const FThermalUseRecord Both = Frame(Touched);
    TestTrue(FString::Printf(TEXT("a frame counts its prints and tells the largest share (%d, %.3f), beside its spots (%d)"), Both.NumPrints, Both.LargestShare, Both.NumSpots),
        Both.NumPrints == 2 && Both.LargestShare > 0.3f && Both.LargestShare < 0.6f && Both.NumSpots > 10);
    Thermal->ClearThermalPrints();
    Picture();
    TestTrue(TEXT("the prints gone, it has one line"), LinesOf(Touched).Num() == 1 && Frame(Touched).NumPrints == 0);
    Touched->Destroy();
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
    Near->FindComponentByClass<UThermalUseComponent>()->Spots[200].Name = FName("warmest");
    Near->FindComponentByClass<UThermalUseComponent>()->Spots[200].RiseStanding_C = 17.0f;
    Picture();
    Records.Reset();
    T->RecordHeatFromUse(Records);
    const FThermalUseRecord* const Counted = Records.FindByPredicate([&](const FThermalUseRecord& R) { return R.Actor == FRsNameRegistry::NameForLookup(Near); });
    TestTrue(TEXT("a frame counts more than 24 spots and tells the largest rise, and does not name them"), Counted && Counted->NumSpots == MaxSpots
        && Counted->Warmest_C == 17.0f && Counted->Spots.Num() == 0);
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
    Own->Recipe = NAME_None;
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
    AddExpectedMessage(TEXT("spots need a side above 0"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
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

    // ---- a recipe that finds nothing: tried again when a component comes ----
    {
        const FOwnRecipes Own({ Lamps(TEXT("Holder"), 2, TEXT("holder")) });
        auto Block = [&]()
        {
            AActor* Actor = Fx.World->SpawnActor<AActor>();
            AddBlock(Actor, FVector(100, 100, 100));
            Actor->Tags = { FName("RS_ThermalUse=Holder,parked=5") };
            return Actor;
        };
        auto AddHolder = [](AActor* Actor)
        {
            USceneComponent* Holder = NewObject<USceneComponent>(Actor, TEXT("lamp_holder"));
            Holder->SetupAttachment(Actor->GetRootComponent());
            Holder->RegisterComponent();
        };
        RsNameTestHelpers::FLineCapture Told({ TEXT("Holder, 0 spots") });
        AActor* Late = Block();
        Thermal->RescanActorForThermalTags(Late);
        for (int32 i = 0; i < 3; ++i) { TestEqual(TEXT("no part of it, no spots"), LiveUse(Late)->NumSpots(), 0); }
        AddBlock(Late, FVector(10, 10, 10));
        TestEqual(TEXT("another component is not it"), LiveUse(Late)->NumSpots(), 0);
        TestEqual(TEXT("one line of the log says so"), Told.Lines.Num(), 1);
        AddHolder(Late);
        TestEqual(TEXT("the part has come, and its spots"), DrawnOf(LiveUse(Late)).Num(), 2);
        AActor* Whole2 = Block();
        AddHolder(Whole2);
        Thermal->RescanActorForThermalTags(Whole2);
        const float Rise_C = RiseOf(LiveUse(Whole2), TEXT("Lamp_1"));
        TestTrue(FString::Printf(TEXT("...as warm as one that had it from the start (%.2f)"), Rise_C), Rise_C > 0.0f && RiseOf(LiveUse(Late), TEXT("Lamp_1")) == Rise_C);
    }

    // ---- a hand-made list that changes ----
    AActor* Machine = Fx.World->SpawnActor<AActor>();
    AddBlock(Machine, FVector(100, 100, 100));
    USceneComponent* Arm = NewObject<USceneComponent>(Machine, TEXT("arm"));
    Arm->SetupAttachment(Machine->GetRootComponent());
    Arm->RegisterComponent();
    Arm->SetWorldLocation(FVector(0, 0, 300));
    UThermalUseComponent* Own = NewObject<UThermalUseComponent>(Machine);
    Own->Recipe = NAME_None;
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
    {
        const FOwnRecipes Own({ Lamps(TEXT("Many"), 60) });
        AActor* Wall = Spawn(Lv.World, { TEXT("RS_ThermalUse=Many") });
        Recorder->DispatchPendingRescans();
        TestTrue(TEXT("the first who asks for the number of its spots is told all of them"), LiveUse(Wall) && LiveUse(Wall)->NumSpots() == 60);
    }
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
    {
        const FOwnRecipes Own({ Lamps(TEXT("Lamps"), 1) });
        AActor* Lamp = Fx.World->SpawnActor<AActor>();
        AddBlock(Lamp, FVector(100, 100, 100));
        Lamp->Tags = { FName("RS_Name:UseRpcLamp"), FName("RS_ThermalUse=Lamps") };
        Thermal->RescanActorForThermalTags(Lamp);
        R = Result(Call(TEXT(R"({"actor": "UseRpcLamp"})")));
        const TArray<TSharedPtr<FJsonValue>>* Spots = nullptr;
        const FString Name = R->TryGetArrayField(TEXT("spots"), Spots) && Spots->Num() == 1 ? (*Spots)[0]->AsObject()->GetStringField(TEXT("name")) : FString();
        TestTrue(FString::Printf(TEXT("a spot's name is written in lower case (%s)"), *Name), Name.Equals(TEXT("lamp_1"), ESearchCase::CaseSensitive));
    }

    using RealisticSensorsTests::FRpcReply;
    TestTrue(TEXT("a parked car does not run"), Call(TEXT(R"({"actor": "UseRpcCar", "parked_minutes": 5, "engine": true})")).ErrorMessage().Contains(TEXT("parked car")));
    TestFalse(TEXT("...and nothing changed"), Use->bEngineOn);
    TestTrue(TEXT("an object without heat from use is refused"), Call(TEXT(R"({"actor": "UseRpcPlain"})")).ErrorMessage().Contains(TEXT("carries no heat from use")));
    TestTrue(TEXT("a name nobody has is refused"), Call(TEXT(R"({"actor": "UseRpcNobody"})")).ErrorMessage().Contains(TEXT("no actor with")));
    TestFalse(TEXT("a speed below 0 is refused"), Call(TEXT(R"({"actor": "UseRpcCar", "speed_kmh": -3})")).ErrorMessage().IsEmpty());
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
