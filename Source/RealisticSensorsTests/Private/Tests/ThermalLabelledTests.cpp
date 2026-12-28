// ThermalLabelledTests.cpp — a labelled car that drives is warm by itself (RS ADR-0064; Thermal/ThermalDriving.h,
// UThermalWorldSubsystem's watch, UThermalUseComponent::StartAsSeen).
//
//   .Driving      what counts as driving, and from which step on: sequences at several rates, easing in, a bend, uneven frames, a
//                 script that moves it now and then; and what does not: a car placed in one to five calls, put somewhere else in
//                 every picture, one that trembles, turns on the spot, settles, creeps, is nudged or jumps.
//   .WayRound     which way round it is by its drive: along each of its axes, on a turned car, after it backed out first; one that
//                 goes to and fro is not turned each time.
//   .FrontByParts the same by the parts it names: the words for a wheel's end, wheels before a hood, a hood, an exhaust, nothing.
//   .Label        a labelled car stays without heat until it drives and has it then, settled at its speed; by a mesh's own tag,
//                 a class of another name, a project's recipe for the class; many instances of one actor; one that came late,
//                 that was labelled later or otherwise; the project's switch.
//   .Idles        its engine goes off two minutes after it stood, in one step as in many, and on again when it drives; not while
//                 it is under way, between two moves of a script on a fast thermal clock either, and not that of a tagged car.
//   .Said         a tag, off, a component made by hand and set_thermal_use go before the label, before it drives and after.
//   .Turned       on an actor: the front by the drive, turned round after backing out with its warmth kept; named parts stand.
//   .Sequence     a Level Sequence drives it.
//   .Attached     a wheel that is a labelled actor of its own is no car: its body has a label, a tag or a component.
//   .WatchedAgain a car nobody speaks for any more; labels while the thermal physics is off; a recipe's labels edited in play.
//   .CoolsOff     a car that is cold again gives its line back, and is warm when it drives again.
//   .Prints       a print and the label's heat on one car, whichever came first.
//   .Pooled       a car hidden, put away and used again.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.Labelled; Quit"

#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Channels/MovieSceneChannelProxy.h"
#include "Channels/MovieSceneDoubleChannel.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalUseComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Engine/StaticMesh.h"
#include "LevelSequence.h"
#include "LevelSequenceActor.h"
#include "LevelSequencePlayer.h"
#include "MovieScene.h"
#include "Sections/MovieScene3DTransformSection.h"
#include "Thermal/ThermalDriving.h"
#include "Thermal/ThermalUseRecipes.h"
#include "Tracks/MovieScene3DTransformTrack.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace
{
    constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
    using namespace RS::Thermal::Use;
    using EFront = EThermalUseFront;

    constexpr double Town_m_per_s = 40.0 / 3.6;

    /** A street of a playing world, its thermal clock standing: what is told to it is told by the steps of the world alone. */
    struct FStreet
    {
        RsNameTestHelpers::FGameLevel Lv;
        UThermalWorldSubsystem* Thermal = nullptr;
        USensorWorldSubsystem* Recorder = nullptr;
        TGuardValue<FSoftObjectPath> Restore;   // the project's own recipes are not part of these tests

        FStreet() : Restore(GetMutableDefault<UThermalWorldSubsystem>()->UseRecipes, FSoftObjectPath())
        {
            Thermal = Lv.World->GetSubsystem<UThermalWorldSubsystem>();
            Recorder = Lv.World->GetSubsystem<USensorWorldSubsystem>();
            check(Thermal && Recorder);
            Thermal->TimeOfDayRate_hours_per_sec = 0.0f;
            Lv.InitializeForPlay();
            Lv.BeginPlay();
        }

        /** An actor of one or more boxes; its first is the root. */
        AActor* Car(std::initializer_list<const TCHAR*> Tags)
        {
            AActor* Actor = Lv.World->SpawnActor<AActor>();
            Block(Actor, FVector(450, 180, 150));
            for (const TCHAR* Tag : Tags) { Actor->Tags.Add(FName(Tag)); }
            return Actor;
        }

        static UStaticMeshComponent* Block(AActor* Owner, const FVector& Size, const TCHAR* Name = nullptr, const FVector& At = FVector::ZeroVector)
        {
            UStaticMeshComponent* Mesh = NewObject<UStaticMeshComponent>(Owner, Name ? FName(Name) : NAME_None);
            Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
            if (Owner->GetRootComponent())
            {
                Mesh->SetupAttachment(Owner->GetRootComponent());
                Mesh->SetUsingAbsoluteScale(true);
                Mesh->SetRelativeLocation(At / Owner->GetRootComponent()->GetComponentScale());
            }
            else { Owner->SetRootComponent(Mesh); }
            Mesh->SetRelativeScale3D(Size / 100.0);
            Owner->AddInstanceComponent(Mesh);
            Mesh->RegisterComponent();
            return Mesh;
        }

        /** A step of the world as the engine makes it: late actors are read, then the subsystem ticks. */
        void Step(const float Dt_s = 0.1f)
        {
            Recorder->DispatchPendingRescans();
            Thermal->Tick(Dt_s);
        }

        /** Drive actors along a direction of their own. */
        void Drive(std::initializer_list<AActor*> Cars, const double Speed_m_per_s, const double Seconds, const FVector& Own = FVector::ForwardVector, const float Dt_s = 0.1f)
        {
            for (int32 i = 0; i < FMath::RoundToInt32(Seconds / Dt_s); ++i)
            {
                for (AActor* C : Cars) { C->AddActorWorldOffset(C->GetActorQuat().RotateVector(Own) * Speed_m_per_s * 100.0 * Dt_s); }
                Step(Dt_s);
            }
        }
        void Stand(const double Seconds) { Drive({}, 0.0, Seconds); }
    };

    UThermalUseComponent* UseOf(const AActor* Actor)
    {
        UThermalUseComponent* Use = Actor->FindComponentByClass<UThermalUseComponent>();
        return IsValid(Use) && !Use->IsBeingDestroyed() ? Use : nullptr;
    }

    float WarmthOf(const AActor* Actor, const TCHAR* Spot)
    {
        if (UThermalUseComponent* const Use = UseOf(Actor))
        {
            for (const FThermalUseReading& R : Use->GetSpotRises()) { if (R.Name == FName(Spot)) { return R.Rise_C; } }
        }
        return -1.0f;
    }

    /** Where a spot lies along the actor's own X, cm. */
    double AlongX(const AActor* Actor, const TCHAR* Spot)
    {
        UThermalUseComponent* const Use = UseOf(Actor);
        if (!Use) { return 0.0; }
        const TArray<FThermalUseReading> Names = Use->GetSpotRises();
        const TArray<FDrawnSpot> Spots = Use->DrawnSpots([](FName) { return INDEX_NONE; });
        const int32 i = Names.IndexOfByPredicate([Spot](const FThermalUseReading& R) { return R.Name == FName(Spot); });
        return Spots.IsValidIndex(i) ? FTransform(Actor->GetActorQuat(), Actor->GetActorLocation()).InverseTransformPosition(Spots[i].World.GetLocation()).X : 0.0;
    }

    const FThermalUseRecipe* TheCar()
    {
        const UThermalUseRecipes* const Asset = LoadObject<UThermalUseRecipes>(nullptr, *UThermalWorldSubsystem::UseRecipePaths().Last().ToString());
        return Asset ? Asset->Find(FName("Car")) : nullptr;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledDrivingTest, "RealisticSensors.Thermal.Labelled.Driving", TestFlags)
bool FRSThermalLabelledDrivingTest::RunTest(const FString& Parameters)
{
    constexpr int32 Never = INDEX_NONE;
    /** A car somebody moves; gives the step it was first seen to drive at. */
    struct FRun
    {
        FDriving Seen;
        FVector At = FVector::ZeroVector;
        double Yaw = 0.0;
        FRun() { Seen.Step(FTransform(At), 1.0); }
        bool To(const FVector& Where, const double Dt)
        {
            At = Where;
            Seen.Step(FTransform(FRotator(0.0, Yaw, 0.0), At), Dt);
            return Seen.Drives();
        }
        int32 Go(const double Kmh, const int32 Steps, const double Dt, const FVector& Way = FVector::ForwardVector)
        {
            int32 First = INDEX_NONE;
            for (int32 i = 1; i <= Steps; ++i) { if (To(At + Way * (Kmh / 0.036 * Dt), Dt) && First == INDEX_NONE) { First = i; } }
            return First;
        }
        /** X of each step from here on. */
        int32 Along(TFunctionRef<double(int32)> X, const int32 Steps, TFunctionRef<double(int32)> Dt)
        {
            int32 First = INDEX_NONE;
            for (int32 i = 1; i <= Steps; ++i) { if (To(FVector(X(i), 0, 0), Dt(i)) && First == INDEX_NONE) { First = i; } }
            return First;
        }
    };

    // ---- what is a drive ----
    for (const double Dt : { 0.1, 1.0 / 30.0, 1.0 / 60.0 })
    {
        FRun Town;
        TestEqual(FString::Printf(TEXT("at 40 km/h it drives from the sixth step on: the one onto its mark, and five that go on (dt %g)"), Dt), Town.Go(40.0, 60, Dt), 6);
        TestTrue(FString::Printf(TEXT("...at its speed: %.3f km/h"), Town.Seen.Speed_kmh()), FMath::IsNearlyEqual(Town.Seen.Speed_kmh(), 40.0, 1e-6));
        FRun Reverses;
        TestTrue(TEXT("backwards too, once it is half a metre on"), FMath::IsWithin(Reverses.Go(-7.0, 60, Dt), 6, 22));
    }
    FRun Fast, Faster;
    TestEqual(TEXT("at 240 km/h"), Fast.Go(240.0, 60, 1.0 / 30.0), 6);
    TestEqual(TEXT("nothing on the road goes 260"), Faster.Go(260.0, 60, 1.0 / 30.0), Never);
    FRun Walk, Creep;
    TestTrue(TEXT("a little above 3 km/h"), FMath::IsWithin(Walk.Go(3.2, 300, 1.0 / 30.0), 17, 22));
    TestEqual(TEXT("a little below it does not"), Creep.Go(2.8, 3000, 1.0 / 30.0), Never);

    for (const int32 Rate : { 10, 30, 120 })
    {
        FRun Eases, Bends;   // from rest to 40 km/h in 2 s; a bend of 8 m at 20 km/h
        const int32 Seen = Eases.Along([Rate](const int32 i) { const double T = FMath::Min(double(i) / Rate / 2.0, 1.0); return 40.0 / 0.036 * (2.0 * (T * T * T - T * T * T * T / 2.0) + FMath::Max(double(i) / Rate - 2.0, 0.0)); },
            4 * Rate, [Rate](int32) { return 1.0 / Rate; });
        TestTrue(FString::Printf(TEXT("a sequence that eases in, at %d pictures a second (seen in the %d.)"), Rate, Seen), Seen > 0 && Seen <= Rate);
        int32 Round = Never;
        for (int32 i = 1; i <= Rate; ++i)
        {
            const double A = 20.0 / 0.036 / Rate * i / 800.0;
            Bends.Yaw = FMath::RadiansToDegrees(A);
            if (Bends.To(800.0 * FVector(FMath::Sin(A), 1.0 - FMath::Cos(A), 0.0), 1.0 / Rate) && Round == Never) { Round = i; }
        }
        TestTrue(FString::Printf(TEXT("a bend, at %d (%d)"), Rate, Round), Round >= 6 && Round <= FMath::Max(6, Rate / 6));
    }

    FRandomStream Random(21);
    int32 Latest = 0;
    for (int32 k = 0; k < 200; ++k)   // a constant step each frame, whose frames take one to two parts
    {
        FRun Uneven;
        const int32 First = Uneven.Along([](const int32 i) { return 37.0 * i; }, 60, [&Random](int32) { return Random.FRandRange(1.0 / 45.0, 2.0 / 45.0); });
        Latest = FMath::Max(Latest, First == Never ? 999 : First);
    }
    TestTrue(FString::Printf(TEXT("frames of uneven length, a constant step in each: seen by the seventh (%d)"), Latest), Latest <= 7);

    // Frames of a packaged game that records with ten cameras. A script asks the time in one and moves the car by it in the next.
    const double Frames[] = { 0.4, 0.236, 0.4, 0.122, 0.4, 0.111, 0.4, 0.4, 0.256, 0.4, 0.082, 0.4, 0.148, 0.4, 0.4, 0.191, 0.4, 0.082, 0.4, 0.089, 0.4, 0.105, 0.4, 0.326, 0.267, 0.4, 0.088, 0.4, 0.21, 0.284 };
    constexpr int32 NumFrames = UE_ARRAY_COUNT(Frames);
    for (int32 From = 0; From < NumFrames; ++From)
    {
        FRun Told;
        double Now = 0.0, Asked = 0.0, X = 0.0;
        const int32 First = Told.Along([&](const int32 i) { if (i % 2 == 0) { X = 800.0 * Asked; } return X; }, 40, [&](const int32 i)
        {
            const double Dt = Frames[(From + i) % NumFrames];
            Now += Dt;
            if (i % 2 == 1) { Asked = Now; }
            return Dt;
        });
        TestTrue(FString::Printf(TEXT("a script that moves it in every second frame of a slow game (%d)"), First), First >= 12 && First <= 34);
    }
    // A recording whose captures make every fifth move of a script a long one, at 7 and at 29 km/h: the first by 3 cm a move, the second by 12.
    for (const double Step_cm : { 3.3, 12.4 })
    {
        for (const double Heavy_s : { 0.05, 0.08, 0.12 })
        {
            FRun Hitches;
            const int32 First = Hitches.Along([Step_cm](const int32 i) { return Step_cm * i; }, 200, [Heavy_s](const int32 i) { return i % 5 == 0 ? Heavy_s : 0.014; });
            TestTrue(FString::Printf(TEXT("steps of %g cm, every fifth takes %g s: seen within a second and a half (step %d)"), Step_cm, Heavy_s, First), First > 0 && First <= 41);
        }
    }

    FRun Stepped;   // a metre every tenth of a second; the world steps twelve times in between, so each move is 120 m/s in its step
    TestTrue(TEXT("moves now and then"), Stepped.Along([](const int32 i) { return 100.0 * (i / 12); }, 360, [](int32) { return 0.1 / 12.0; }) == 72);
    TestTrue(FString::Printf(TEXT("...are a drive at their mean speed (%.1f km/h)"), Stepped.Seen.Speed_kmh()), FMath::IsNearlyEqual(Stepped.Seen.Speed_kmh(), 36.0, 2.5));

    // ---- what is none ----
    auto Placed = [this](const TCHAR* What, const TArray<double>& X, const double Dt)
    {
        FRun Car;
        TestEqual(What, Car.Along([&X](const int32 i) { return X[FMath::Min(i, X.Num()) - 1]; }, 100, [Dt](int32) { return Dt; }), static_cast<int32>(INDEX_NONE));
    };
    Placed(TEXT("put on its mark in one step"), { 500 }, 0.1);
    Placed(TEXT("5 m, and 30 cm in the next frame"), { 500, 530 }, 1.0 / 30.0);
    Placed(TEXT("5 m, and 30 cm half a second later"), { 500, 500, 500, 500, 500, 530 }, 0.1);
    Placed(TEXT("in three"), { 500, 530, 560 }, 0.1);
    Placed(TEXT("in five even ones"), { 100, 200, 300, 400, 500 }, 0.1);
    FRun Trembles, Shakes, Turns, Rolls, Fallen, Nudged;
    TestEqual(TEXT("one that trembles by 8 mm"), Trembles.Along([](const int32 i) { return 0.8 * (i % 2); }, 3000, [](int32) { return 1.0 / 30.0; }), Never);
    TestEqual(TEXT("...or by 10 cm"), Shakes.Along([](const int32 i) { return 10.0 * (i % 2); }, 3000, [](int32) { return 1.0 / 30.0; }), Never);
    FRun Limps;
    TestEqual(TEXT("steps of 40 and 20 cm in turn, in even frames: ten of them are a drive, not five"), Limps.Along([](const int32 i) { return 30.0 * i + 10.0 * (i % 2); }, 300, [](int32) { return 1.0 / 30.0; }), 11);
    bool bTurned = false, bRolled = false;
    for (int32 i = 1; i <= 600; ++i)
    {
        Turns.Yaw = 6.0 * i;   // on the spot, about a point a hand from its middle
        bTurned |= Turns.To(30.0 * FVector(FMath::Cos(0.1047 * i), FMath::Sin(0.1047 * i), 0.0), 1.0 / 30.0);
        Rolls.At.X += 37.0;   // a wheel of 33 cm at 40 km/h
        Rolls.Seen.Step(FTransform(FRotator(-64.0 * i, 0.0, 0.0), Rolls.At), 1.0 / 30.0);
        bRolled |= Rolls.Seen.Drives();
    }
    TestFalse(TEXT("one that turns on the spot"), bTurned);
    TestFalse(TEXT("a wheel that rolls"), bRolled);
    TestEqual(TEXT("one that settles on its wheels, or stands on a lift"), Fallen.Go(20.0, 60, 1.0 / 30.0, FVector::DownVector), Never);
    Nudged.Go(5.0, 11, 1.0 / 30.0);
    TestEqual(TEXT("a nudge of half a metre, of which the first step does not count"), Nudged.Go(0.0, 60, 1.0 / 30.0), Never);

    int32 Slips[2] = {};
    for (int32 bLine = 0; bLine < 2; ++bLine)
    {
        FRun Scattered;
        for (int32 i = 0; i < 10000; ++i)
        {
            const double X = Random.FRandRange(-400.0, 400.0), Y = bLine ? 0.0 : Random.FRandRange(-400.0, 400.0);
            Slips[bLine] += Scattered.To(FVector(X, Y, 0.0), 0.1);
        }
    }
    TestEqual(TEXT("put somewhere else within 4 m in each of 10 000 pictures"), Slips[0], 0);
    TestTrue(FString::Printf(TEXT("...on a line, the way it points: once in 250 000 or so (%d of 10 000)"), Slips[1]), Slips[1] <= 1);

    // ---- while it drives ----
    FRun Jumping;
    Jumping.Go(40.0, 60, 0.1);
    Jumping.To(Jumping.At + FVector(5000, 0, 0), 0.1);
    TestFalse(TEXT("a jump ends the drive"), Jumping.Seen.Drives());
    TestEqual(TEXT("...and it begins again after it"), Jumping.Go(40.0, 10, 0.1), 5);

    FRun Stops;
    Stops.Go(40.0, 60, 0.1);
    TestTrue(TEXT("it moves"), Stops.Seen.Moves() && Stops.Seen.IsUnderWay());
    Stops.Go(0.0, 1, 0.1);
    TestTrue(TEXT("standing is seen at once; it is under way for a second"), !Stops.Seen.Moves() && Stops.Seen.IsUnderWay());
    Stops.Go(0.0, 10, 0.1);
    TestTrue(TEXT("...and then no longer"), !Stops.Seen.IsUnderWay() && !Stops.Seen.Drives() && Stops.Seen.Speed_kmh() == 0.0);

    FRun Paused;
    Paused.Go(40.0, 5, 0.1);
    Paused.To(Paused.At + FVector(100, 0, 0), 0.0);
    TestFalse(TEXT("a step of no length says nothing"), Paused.Seen.Drives());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledWayRoundTest, "RealisticSensors.Thermal.Labelled.WayRound", TestFlags)
bool FRSThermalLabelledWayRoundTest::RunTest(const FString& Parameters)
{
    auto Go = [](FDriving& Seen, FTransform& At, const FVector& Own, const double Kmh, const double Metres)
    {
        constexpr double Dt = 1.0 / 30.0;
        for (double Left = Metres * 100.0; Left > 0.0; Left -= Kmh / 0.036 * Dt)
        {
            At.AddToTranslation(At.GetRotation().RotateVector(Own) * (Kmh / 0.036 * Dt));
            Seen.Step(At, Dt);
        }
    };
    const TPair<FVector, EFront> Ways[] = { { FVector(1, 0.2, 0), EFront::PlusX }, { FVector(-1, 0.2, 0), EFront::MinusX },
        { FVector(-0.2, 1, 0), EFront::PlusY }, { FVector(0.2, -1, 0), EFront::MinusY } };
    for (const TPair<FVector, EFront>& Way : Ways)
    {
        for (const double Yaw : { 0.0, 130.0 })
        {
            FDriving Seen;
            FTransform At(FRotator(0, Yaw, 0), FVector(300, -200, 0));
            Seen.Step(At, 1.0);
            Go(Seen, At, Way.Key.GetSafeNormal(), 30.0, 2.0);
            TestEqual(FString::Printf(TEXT("the axis it drives along, %s, turned by %g"), *Way.Key.ToString(), Yaw), static_cast<int32>(Seen.Front()), static_cast<int32>(Way.Value));
        }
    }

    // Out of a parking place backwards at 5 km/h, then away.
    FDriving Seen;
    FTransform At;
    Seen.Step(At, 1.0);
    Go(Seen, At, FVector::BackwardVector, 5.0, 6.0);
    TestTrue(TEXT("backing out it is taken for its front"), Seen.Drives() && Seen.Front() == EFront::MinusX);
    double Metres = 0.0;
    while (Seen.Front() != EFront::PlusX && Metres < 50.0) { Go(Seen, At, FVector::ForwardVector, 30.0, 0.25); Metres += 0.25; }
    TestTrue(FString::Printf(TEXT("driving off it is the right way round within a few metres (%.2f m)"), Metres), Metres > 0.0 && Metres <= 4.0);
    Go(Seen, At, FVector::ForwardVector, 30.0, 50.0);
    Go(Seen, At, FVector::BackwardVector, 5.0, 10.0);
    TestTrue(TEXT("...and stays so when it backs into the next place"), Seen.Front() == EFront::PlusX);

    // To and fro by 1.5 m, again and again, and then by 6 m.
    for (const TPair<double, int32>& Shuttle : { TPair<double, int32>(1.5, 0), TPair<double, int32>(6.0, 40) })
    {
        FDriving Works;
        FTransform There;
        Works.Step(There, 1.0);
        Go(Works, There, FVector::ForwardVector, 10.0, 1.1);   // so that each way back outweighs what came before
        TestTrue(TEXT("it drives"), Works.Drives());
        int32 Turns = 0;
        for (int32 i = 0; i < 40; ++i)
        {
            const EFront Was = Works.Front();
            Go(Works, There, i % 2 ? FVector::ForwardVector : FVector::BackwardVector, 10.0, Shuttle.Key);
            Turns += Works.Front() != Was;
        }
        TestTrue(FString::Printf(TEXT("one that shuttles by %g m is turned no more than once a way (%d)"), Shuttle.Key, Turns), Turns <= Shuttle.Value);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledFrontByPartsTest, "RealisticSensors.Thermal.Labelled.FrontByParts", TestFlags)
bool FRSThermalLabelledFrontByPartsTest::RunTest(const FString& Parameters)
{
    const FThermalUseRecipe* const Car = TheCar();
    if (!TestNotNull(TEXT("the plugin's Car"), Car)) { return false; }
    TestTrue(TEXT("it stands for the label Car, and nothing else of the plugin's does for any"), Car->ForLabels == TArray<FString>{ TEXT("Car") }
        && LoadObject<UThermalUseRecipes>(nullptr, *UThermalWorldSubsystem::UseRecipePaths().Last().ToString())->Find(FName("ElectricCar"))->ForLabels.Num() == 0);

    const FThermalUsePart& Wheels = *Car->Parts.FindByPredicate([](const FThermalUsePart& P) { return P.Kind == EThermalUsePartKind::Wheels; });
    for (const TCHAR* Front : { TEXT("wheel_front_left"), TEXT("WheelFL"), TEXT("Wheel_FR"), TEXT("tire.LF"), TEXT("FrontTyreR"), TEXT("Wheel_F_R"), TEXT("wheel_R_F"), TEXT("SM_Wheel_RF_2") })
    {
        TestEqual(FString::Printf(TEXT("'%s' is a front wheel"), Front), EndOfWheel(Wheels, Front), 1);
    }
    for (const TCHAR* Rear : { TEXT("wheel_rear_left"), TEXT("WheelRL"), TEXT("Wheel_BR"), TEXT("tire.LB"), TEXT("BackTyre"), TEXT("Wheel_R_R"), TEXT("wheel_L_R"), TEXT("Wheel_B_L"), TEXT("SM_Wheel_RR") })
    {
        TestEqual(FString::Printf(TEXT("'%s' is a rear wheel"), Rear), EndOfWheel(Wheels, Rear), -1);
    }
    for (const TCHAR* Neither : { TEXT("wheel"), TEXT("Wheel_01"), TEXT("wheel_R"), TEXT("wheel_left"), TEXT("Wheel_1_L") })
    {
        TestEqual(FString::Printf(TEXT("'%s' does not say"), Neither), EndOfWheel(Wheels, Neither), 0);
    }

    const FBox Box(FVector(-225, -90, 0), FVector(225, 90, 150)), Across(FVector(-90, -225, 0), FVector(90, 225, 150));
    auto Part = [](const TCHAR* Name, const FVector& At) { FModelPart P; P.Name = FName(Name); P.Kind = TEXT("component"); P.Center = At; return P; };
    auto Says = [&](const FBox& On, std::initializer_list<FModelPart> Parts, const TOptional<EFront> Want, const TCHAR* What)
    {
        const TOptional<EFront> Got = FrontByParts(*Car, On, TArray<FModelPart>(Parts));
        TestTrue(FString::Printf(TEXT("%s (%d)"), What, Got ? static_cast<int32>(*Got) : -1), Got == Want);
    };
    Says(Box, { Part(TEXT("WheelFL"), FVector(-140, -80, 30)), Part(TEXT("WheelRL"), FVector(130, -80, 30)) }, EFront::MinusX, TEXT("from the rear wheels to the front ones"));
    Says(Across, { Part(TEXT("WheelFL"), FVector(80, 140, 30)), Part(TEXT("WheelFR"), FVector(-80, 140, 30)) }, EFront::PlusY, TEXT("the front ones alone"));
    Says(Box, { Part(TEXT("WheelRL"), FVector(130, -80, 30)), Part(TEXT("Hood"), FVector(150, 0, 90)) }, EFront::MinusX, TEXT("wheels go before a hood"));
    Says(Box, { Part(TEXT("Hood"), FVector(-150, 0, 90)) }, EFront::MinusX, TEXT("a hood lies in front"));
    Says(Box, { Part(TEXT("Exhaust_L"), FVector(-220, 50, 20)) }, EFront::PlusX, TEXT("an exhaust lies behind"));
    Says(Box, { Part(TEXT("Wheel_01"), FVector(-140, 0, 30)), Part(TEXT("Door"), FVector(-100, 0, 80)) }, {}, TEXT("no part that says"));
    Says(Box, { Part(TEXT("WheelFL"), FVector(-5, -80, 30)) }, {}, TEXT("a front wheel in the middle says nothing"));
    Says(Box, { Part(TEXT("WheelFL"), FVector(130, -88, 30)) }, EFront::PlusX, TEXT("one wheel: along its length, not to its side"));
    Says(Box, { Part(TEXT("Hood"), FVector(10, 0, 90)) }, {}, TEXT("...nor does a hood there"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledLabelTest, "RealisticSensors.Thermal.Labelled.Label", TestFlags)
bool FRSThermalLabelledLabelTest::RunTest(const FString& Parameters)
{
    FStreet S;
    AActor* Driven = S.Car({ TEXT("RS_Seg=Car") });
    AActor* Parked = S.Car({ TEXT("RS_Seg=car") });
    AActor* Other = S.Car({ TEXT("RS_Seg=Truck") });
    AActor* Plain = S.Car({});
    AActor* ByMesh = S.Car({});
    ByMesh->FindComponentByClass<UStaticMeshComponent>()->ComponentTags.Add(FName("RS_Seg=14"));
    AActor* Park = S.Lv.World->SpawnActor<AActor>();
    auto* Many = NewObject<UInstancedStaticMeshComponent>(Park);
    Many->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    Park->SetRootComponent(Many);
    Park->Tags.Add(FName("RS_Seg=Car"));
    Many->RegisterComponent();
    Many->AddInstance(FTransform::Identity);
    Many->AddInstance(FTransform(FVector(500, 0, 0)));
    RealisticSensorsTests::FTextCapture SaidThree(TEXT("3 object(s) carry the label of a vehicle"));
    RealisticSensorsTests::FTextCapture SaidCrowd(TEXT("1 more draw many instances"));
    S.Thermal->RescanWorldForThermalTags();
    S.Stand(2.0);
    TestEqual(TEXT("three are watched: not a truck, a thing without a label or a car park of one actor"), S.Thermal->NumWatchedVehicles(), 3);
    TestTrue(TEXT("the log says how many, once"), SaidThree.Num() == 1 && SaidCrowd.Num() == 1);
    TestTrue(TEXT("nobody drives: nothing is in use"), S.Thermal->GetThermalUses().Num() == 0 && !UseOf(Driven));

    RealisticSensorsTests::FTextCapture SaidDrives(TEXT("Car by its label Car, seen to drive at 40 km/h, its front +X (the way it drives)"));
    S.Drive({ Driven, Other, Plain, ByMesh, Park }, Town_m_per_s, 0.6);
    if (!TestNotNull(TEXT("it drives: it is in use"), UseOf(Driven))) { return false; }
    TestTrue(FString::Printf(TEXT("as a car in use that has driven so for long (tyre %.2f, exhaust %.2f)"), WarmthOf(Driven, TEXT("tyre_front_left")), WarmthOf(Driven, TEXT("exhaust_tip"))),
        FMath::IsNearlyEqual(WarmthOf(Driven, TEXT("tyre_front_left")), 12.0f, 0.01f) && FMath::IsNearlyEqual(WarmthOf(Driven, TEXT("exhaust_tip")), 30.0f, 0.01f)
        && UseOf(Driven)->IsByLabel() && UseOf(Driven)->bEngineOn && FMath::IsNearlyEqual(UseOf(Driven)->GetSpeed_kmh(), 40.0f, 0.01f));
    TestTrue(TEXT("...by its mesh's own label too"), FMath::IsNearlyEqual(WarmthOf(ByMesh, TEXT("tyre_front_left")), 12.0f, 0.01f));
    TestTrue(TEXT("the others drove too, and are none of it"), !UseOf(Other) && !UseOf(Plain) && !UseOf(Park));
    TestTrue(TEXT("the one that stood is as it was"), !UseOf(Parked) && S.Thermal->NumWatchedVehicles() == 1);

    TestEqual(TEXT("one line each: label, speed and front"), SaidDrives.Num(), 2);

    // ---- one that comes while the world plays, one labelled later, one whose label changes ----
    AActor* Late = S.Car({ TEXT("RS_Seg=Car") });
    Plain->Tags.Add(FName("RS_Seg=Car"));
    S.Recorder->NotifyActorMutated(Plain);
    S.Step();
    TestEqual(TEXT("a late one and one labelled later are watched"), S.Thermal->NumWatchedVehicles(), 3);
    S.Drive({ Late, Plain }, Town_m_per_s, 0.7);
    TestTrue(TEXT("...and are warm once they drive"), UseOf(Late) && UseOf(Plain));
    Plain->Tags = { FName("RS_Seg=Truck") };
    S.Recorder->NotifyActorMutated(Plain);
    S.Step();
    TestTrue(TEXT("one that is no car any more is as unused"), !UseOf(Plain) && UseOf(Late));
    Late->Destroy();

    // ---- the speed of its first second counts, and no later one: the thermal clock stands ----
    AActor* Starts = S.Car({ TEXT("RS_Seg=Car") });
    S.Step();
    S.Drive({ Starts }, 10.0 / 3.6, 0.7);
    const float Slow = WarmthOf(Starts, TEXT("tyre_front_left"));
    S.Drive({ Starts }, Town_m_per_s, 1.2);
    const float Quick = WarmthOf(Starts, TEXT("tyre_front_left"));
    S.Drive({ Starts }, 30.0, 3.0);
    TestTrue(FString::Printf(TEXT("a car that sets off slowly (%.2f, %.2f, %.2f)"), Slow, Quick, WarmthOf(Starts, TEXT("tyre_front_left"))),
        FMath::IsNearlyEqual(Slow, 3.0f, 0.05f) && Quick > 8.0f && Quick < 12.0f && WarmthOf(Starts, TEXT("tyre_front_left")) == Quick);
    Starts->Destroy();

    // ---- a project's recipe for a class of its own, and one that takes the plugin's class ----
    {
        TStrongObjectPtr<UThermalUseRecipes> Own(NewObject<UThermalUseRecipes>());
        FThermalUseRecipe& Lorry = Own->Recipes.AddDefaulted_GetRef();
        Lorry.Name = FName("Lorry");
        Lorry.ForLabels = { TEXT("Bus"), TEXT(" truck ") };
        Lorry.Parts.AddDefaulted_GetRef().Spots.AddDefaulted_GetRef().Name = FName("cab");
        FThermalUseRecipe& Taxi = Own->Recipes.AddDefaulted_GetRef();
        Taxi = Lorry;
        Taxi.Name = FName("Taxi");
        Taxi.ForLabels = { TEXT("CAR") };
        TGuardValue<FSoftObjectPath> With(GetMutableDefault<UThermalWorldSubsystem>()->UseRecipes, FSoftObjectPath(Own.Get()));
        S.Recorder->RescanAllSensors();
        S.Step();
        S.Drive({ Other, Parked }, Town_m_per_s, 0.7);
        TestTrue(TEXT("the project's recipe stands for its class"), UseOf(Other) && UseOf(Other)->Recipe == FName("Lorry"));
        TestTrue(TEXT("...and before the plugin's for the same one"), UseOf(Parked) && UseOf(Parked)->Recipe == FName("Taxi"));
        TestTrue(TEXT("a car on the road when the recipe came is watched for it"), !UseOf(Driven));

        // One that takes the plugin's recipe's name takes its labels too: here none.
        Taxi.Name = FName("Car");
        Taxi.ForLabels.Reset();
        S.Recorder->RescanAllSensors();
        S.Step();
        S.Drive({ Other, Parked }, Town_m_per_s, 0.7);
        TestTrue(TEXT("a project's Car without a label: the label Car warms nothing"), UseOf(Other) && !UseOf(Parked) && !UseOf(Driven));
    }
    S.Recorder->RescanAllSensors();
    S.Step();
    TestTrue(TEXT("without that asset a truck is nothing again"), !UseOf(Other) && !UseOf(Parked));

    // ---- the project's switch ----
    S.Drive({ Driven }, Town_m_per_s, 0.7);
    TestNotNull(TEXT("on"), UseOf(Driven));
    S.Thermal->bWarmLabelledVehicles = false;
    RealisticSensorsTests::FTextCapture SaidOff(TEXT("labelled vehicles are no longer warm by themselves")), SaidCount(TEXT("carry the label of a vehicle"));
    S.Drive({ Driven, Parked }, Town_m_per_s, 0.8);
    TestTrue(TEXT("the log says that, and not that no object carries the label"), SaidOff.Num() == 1 && SaidCount.Num() == 0);
    TestTrue(TEXT("off: nothing is warm by its label, nothing watched"), S.Thermal->NumWatchedVehicles() == 0 && !UseOf(Driven) && !UseOf(Parked));
    S.Thermal->bWarmLabelledVehicles = true;
    S.Drive({ Driven }, Town_m_per_s, 0.8);
    TestTrue(TEXT("on again"), UseOf(Driven) && !UseOf(Parked));
    S.Thermal->ClearAllStageAuthoring(/*bThermalScene*/ true, /*bSensors*/ false, /*bOccluders*/ false, /*bAlsoStripTags*/ true, {});
    TestNull(TEXT("a stage's clear takes it"), UseOf(Driven));
    S.Drive({ Driven }, Town_m_per_s, 0.8);
    TestNotNull(TEXT("...and it is watched again"), UseOf(Driven));
    TestTrue(TEXT("on by default, two minutes"), GetDefault<UThermalWorldSubsystem>()->bWarmLabelledVehicles && GetDefault<UThermalWorldSubsystem>()->LabelledVehicleIdle_min == 2.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledIdlesTest, "RealisticSensors.Thermal.Labelled.Idles", TestFlags)
bool FRSThermalLabelledIdlesTest::RunTest(const FString& Parameters)
{
    FStreet S;
    AActor* OneStep = S.Car({ TEXT("RS_Seg=Car") });
    AActor* ManySteps = S.Car({ TEXT("RS_Seg=Car") });
    AActor* Tagged = S.Car({ TEXT("RS_Seg=Car"), TEXT("RS_ThermalUse=Car") });
    S.Thermal->RescanWorldForThermalTags();
    S.Step();
    S.Drive({ OneStep, ManySteps, Tagged }, Town_m_per_s, 5.0);
    if (!TestTrue(TEXT("all three are in use"), UseOf(OneStep) && UseOf(ManySteps) && UseOf(Tagged) && !UseOf(Tagged)->IsByLabel())) { return false; }
    UseOf(OneStep)->Advance(600.0);
    TestTrue(TEXT("ten minutes of the thermal clock while it drives: the engine runs"), UseOf(OneStep)->bEngineOn);

    S.Stand(3.0);
    for (AActor* C : { OneStep, ManySteps, Tagged }) { TestTrue(TEXT("standing, the thermal clock standing too: the engine runs"), UseOf(C)->bEngineOn); }
    // It has stood: the bonnet warms toward 24 while the engine idles, and cools with it off.
    UseOf(OneStep)->Advance(119.0);
    TestTrue(TEXT("a minute and 59 s: it idles"), UseOf(OneStep)->bEngineOn);
    UseOf(OneStep)->Advance(601.0);
    for (int32 i = 0; i < 7200; ++i) { UseOf(ManySteps)->Advance(0.1); }
    UseOf(Tagged)->Advance(720.0);
    TestTrue(TEXT("twelve minutes: it went off"), !UseOf(OneStep)->bEngineOn && !UseOf(ManySteps)->bEngineOn);
    for (const TCHAR* Spot : { TEXT("bonnet_rear"), TEXT("grille"), TEXT("exhaust_tip"), TEXT("tyre_rear_left") })
    {
        const float A = WarmthOf(OneStep, Spot), B = WarmthOf(ManySteps, Spot);
        TestTrue(FString::Printf(TEXT("%s: a long step gives what small ones give (%.4f, %.4f)"), Spot, A, B), FMath::IsNearlyEqual(A, B, 0.01f) && A > 0.5f);
    }
    TestTrue(TEXT("a tagged car's engine is its tag's"), UseOf(Tagged)->bEngineOn && WarmthOf(Tagged, TEXT("exhaust_tip")) > 20.0f && WarmthOf(OneStep, TEXT("exhaust_tip")) < 10.0f);

    // The same by hand: 2 minutes with the engine on, 10 with it off.
    const FThermalUseSpot Tip = *[] { TArray<FString> P; static TArray<FThermalUseSpot> Spots; Spots = PlaceRecipe(*TheCar(), FBox(FVector(-225, -90, 0), FVector(225, 90, 150)), EFront::PlusX, {}, P);
        return Spots.FindByPredicate([](const FThermalUseSpot& T) { return T.Name == FName("exhaust_tip"); }); }();
    const float Speed = UseOf(ManySteps)->GetSpeed_kmh();
    const double Want = Step(Tip, Step(Tip, Settled(Tip, FDrive{ true, 40.0f, 1.0f }), FDrive{ true, Speed, 1.0f }, 120.0), FDrive{ false, Speed, 1.0f }, 600.0).Rise_C;
    TestTrue(FString::Printf(TEXT("...and that is two minutes on and ten off (%.4f, %.4f)"), WarmthOf(ManySteps, TEXT("exhaust_tip")), Want),
        FMath::IsNearlyEqual(WarmthOf(ManySteps, TEXT("exhaust_tip")), static_cast<float>(Want), 0.01f));

    S.Drive({ OneStep }, Town_m_per_s, 0.7);
    TestTrue(TEXT("it drives again: the engine runs"), UseOf(OneStep)->bEngineOn && !UseOf(ManySteps)->bEngineOn);
    S.Stand(2.0);
    UseOf(OneStep)->Advance(110.0);
    S.Drive({ OneStep }, Town_m_per_s, 0.7);
    S.Stand(2.0);
    UseOf(OneStep)->Advance(110.0);
    TestTrue(TEXT("two stops of less than two minutes do not add up"), UseOf(OneStep)->bEngineOn);

    // A script moves it in every third step, and the thermal clock makes six minutes in each.
    S.Drive({ OneStep }, Town_m_per_s, 0.7);
    S.Thermal->TimeOfDayRate_hours_per_sec = 1.0f;
    int32 Off = 0;
    for (int32 i = 0; i < 60; ++i)
    {
        if (i % 3 == 0) { OneStep->AddActorWorldOffset(FVector(0.3 * Town_m_per_s * 100.0, 0, 0)); }
        S.Step();
        Off += !UseOf(OneStep)->bEngineOn;
    }
    TestEqual(TEXT("between two moves of a script its engine runs, however fast the thermal clock"), Off, 0);
    S.Thermal->TimeOfDayRate_hours_per_sec = 0.0f;
    S.Stand(1.2);

    S.Thermal->LabelledVehicleIdle_min = 0.0f;
    UseOf(OneStep)->Advance(1.0);
    TestFalse(TEXT("no idling: off as soon as it stands"), UseOf(OneStep)->bEngineOn);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledSaidTest, "RealisticSensors.Thermal.Labelled.Said", TestFlags)
bool FRSThermalLabelledSaidTest::RunTest(const FString& Parameters)
{
    FStreet S;
    USensorApiSubsystem* const Api = S.Lv.World->GetSubsystem<USensorApiSubsystem>();
    if (!TestNotNull(TEXT("the API"), Api)) { return false; }
    auto Tell = [&](AActor* Car, const TCHAR* More)
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "set_thermal_use", "params": {"actor": "%s"%s}})"), *Car->GetName(), More)).ErrorMessage();
    };
    auto Tag = [&](AActor* Car, const TCHAR* Text)
    {
        Car->Tags = { FName("RS_Seg=Car") };
        if (Text) { Car->Tags.Add(FName(Text)); }
        S.Recorder->NotifyActorMutated(Car);
    };

    AActor* Off = S.Car({ TEXT("RS_Seg=Car"), TEXT("RS_ThermalUse=off") });
    AActor* Electric = S.Car({ TEXT("RS_Seg=Car"), TEXT("RS_ThermalUse=ElectricCar,speed=0") });
    AActor* Mistyped = S.Car({ TEXT("RS_Seg=Car"), TEXT("RS_ThermalUse=Kar") });
    AActor* ByHand = S.Car({ TEXT("RS_Seg=Car") });
    UThermalUseComponent* const Hand = NewObject<UThermalUseComponent>(ByHand);
    Hand->Recipe = FName("Car");
    Hand->SpeedOverride_kmh = 110.0f;
    ByHand->AddInstanceComponent(Hand);
    Hand->RegisterComponent();
    AActor* Free = S.Car({ TEXT("RS_Seg=Car") });
    AddExpectedMessage(TEXT("'Kar' is not a recipe"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 0);
    RealisticSensorsTests::FTextCapture SaidOne(TEXT("1 object(s) carry the label of a vehicle and no RS_ThermalUse= tag"));
    S.Thermal->RescanWorldForThermalTags();
    S.Step();
    TestEqual(TEXT("one alone is watched"), S.Thermal->NumWatchedVehicles(), 1);
    TestEqual(TEXT("...and the log counts that one, not the one with a component made by hand"), SaidOne.Num(), 1);
    TestTrue(TEXT("a watched car that has not driven is refused, with the reason"), Tell(Free, TEXT("")).Contains(TEXT("once it was seen to drive")));
    S.Drive({ Off, Electric, Mistyped, ByHand, Free }, Town_m_per_s, 1.0);
    TestTrue(TEXT("off drives and is as unused; so is one whose tag is refused"), !UseOf(Off) && !UseOf(Mistyped));
    TestTrue(TEXT("a tag goes before the label"), UseOf(Electric) && UseOf(Electric)->Recipe == FName("ElectricCar") && WarmthOf(Electric, TEXT("tyre_front_left")) == 0.0f);
    TestTrue(TEXT("a component made by hand too"), UseOf(ByHand) == Hand && !Hand->IsByLabel() && WarmthOf(ByHand, TEXT("tyre_front_left")) == 22.0f);
    if (!TestNotNull(TEXT("the free one is warm by its label"), UseOf(Free))) { return false; }

    // ---- what is said once it is warm ----
    TestTrue(TEXT("a call that only reads changes nothing"), Tell(Free, TEXT("")).IsEmpty() && UseOf(Free)->IsByLabel());
    TestTrue(TEXT("set_thermal_use is taken"), Tell(Free, TEXT(R"(, "engine": true)")).IsEmpty() && !UseOf(Free)->IsByLabel());
    S.Stand(2.0);
    UseOf(Free)->Advance(1200.0);
    TestTrue(TEXT("...and stands: its engine idles for good"), UseOf(Free)->bEngineOn);
    TestTrue(TEXT("it can be parked"), Tell(Free, TEXT(R"(, "parked_minutes": 5)")).IsEmpty() && !UseOf(Free)->bEngineOn);
    S.Drive({ Free }, Town_m_per_s, 1.0);
    TestFalse(TEXT("...and its engine stays off when it moves"), UseOf(Free)->bEngineOn);

    // ---- tags that come and go ----
    AActor* Later = S.Car({ TEXT("RS_Seg=Car") });
    S.Step();
    S.Drive({ Later }, Town_m_per_s, 1.0);
    UThermalUseComponent* const Was = UseOf(Later);
    Tag(Later, TEXT("RS_ThermalUse=Car,speed=110"));
    TestTrue(TEXT("a tag takes the label's component over"), Was && UseOf(Later) == Was && Was->bMadeByTag && !Was->IsByLabel() && WarmthOf(Later, TEXT("tyre_front_left")) == 22.0f);
    Tag(Later, TEXT("RS_ThermalUse=off"));
    S.Drive({ Later }, Town_m_per_s, 1.0);
    TestNull(TEXT("off takes it"), UseOf(Later));
    Tag(Later, nullptr);
    S.Drive({ Later }, Town_m_per_s, 1.0);
    TestTrue(TEXT("no tag: its label counts again"), UseOf(Later) && UseOf(Later)->IsByLabel());
    Tag(Later, TEXT("RS_ThermalUse=off"));
    TestNull(TEXT("off takes what the label made"), UseOf(Later));
    Tag(ByHand, TEXT("RS_ThermalUse=off"));
    TestTrue(TEXT("off silences one made by hand"), UseOf(ByHand) == Hand && !Hand->HoldsAnything() && Hand->GetSpotRises().Num() == 0);
    Tag(ByHand, nullptr);
    TestTrue(TEXT("...while the tag is there, and what it was told stays"), Hand->HoldsAnything() && Hand->SpeedOverride_kmh == 110.0f && WarmthOf(ByHand, TEXT("tyre_front_left")) == 22.0f);

    FUseTag Read;
    FString Error;
    TestTrue(TEXT("off, in any case"), ParseTag(TEXT("OFF"), { FName("Car") }, Read, Error) && Read.bOff);
    TestTrue(TEXT("...and alone"), !ParseTag(TEXT("off,speed=4"), { FName("Car") }, Read, Error) && Error.Contains(TEXT("stands alone")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledTurnedTest, "RealisticSensors.Thermal.Labelled.Turned", TestFlags)
bool FRSThermalLabelledTurnedTest::RunTest(const FString& Parameters)
{
    FStreet S;
    AActor* Backs = S.Car({ TEXT("RS_Seg=Car") });
    AActor* Reversed = S.Car({ TEXT("RS_Seg=Car") });   // a model whose front is -X
    AActor* Pushed = S.Car({ TEXT("RS_Seg=Car") });
    AActor* Named = S.Car({ TEXT("RS_Seg=Car") });
    FStreet::Block(Named, FVector(60, 20, 60), TEXT("WheelFL"), FVector(140, -80, -45));
    FStreet::Block(Named, FVector(60, 20, 60), TEXT("WheelRL"), FVector(-130, -80, -45));
    S.Thermal->RescanWorldForThermalTags();
    S.Step();
    RealisticSensorsTests::FTextCapture SaidBackwards(TEXT("its front -X (the way it drives)"));
    RealisticSensorsTests::FTextCapture SaidByParts(TEXT("its front +X (by the parts it names)"));
    RealisticSensorsTests::FTextCapture SaidRound(TEXT("its front +X (turned round, it has driven more that way by now)"));
    S.Drive({ Backs, Reversed, Named }, 5.0 / 3.6, 4.0, FVector::BackwardVector);
    S.Drive({ Pushed }, 5.0, 2.0, FVector::RightVector);
    TestNull(TEXT("pushed across its length, it does not drive"), UseOf(Pushed));
    S.Drive({ Pushed }, 5.0, 0.6);
    TestTrue(TEXT("...and then along it, it does"), UseOf(Pushed) && UseOf(Pushed)->Front == EFront::PlusX);
    TestTrue(TEXT("backing out, a car that names nothing has its grille behind"), AlongX(Backs, TEXT("grille")) < -100.0 && AlongX(Reversed, TEXT("grille")) < -100.0);
    TestTrue(TEXT("one that names its wheels has it in front"), AlongX(Named, TEXT("grille")) > 100.0);

    UseOf(Backs)->Advance(300.0);
    const float Tyre = WarmthOf(Backs, TEXT("tyre_front_left")), Grille = WarmthOf(Backs, TEXT("grille"));
    S.Drive({ Backs, Named }, 30.0 / 3.6, 1.0);
    S.Drive({ Reversed }, 30.0 / 3.6, 1.0, FVector::BackwardVector);
    TestTrue(TEXT("driving off, it is turned round"), AlongX(Backs, TEXT("grille")) > 100.0 && UseOf(Backs)->Front == EFront::PlusX);
    TestTrue(FString::Printf(TEXT("...as warm as it was (%.3f, %.3f; %.3f, %.3f)"), Tyre, WarmthOf(Backs, TEXT("tyre_front_left")), Grille, WarmthOf(Backs, TEXT("grille"))),
        Tyre > 0.1f && WarmthOf(Backs, TEXT("tyre_front_left")) == Tyre && WarmthOf(Backs, TEXT("grille")) == Grille);
    TestTrue(FString::Printf(TEXT("the log says which way round and why (%d, %d, %d)"), SaidBackwards.Num(), SaidByParts.Num(), SaidRound.Num()),
        SaidBackwards.Num() == 2 && SaidByParts.Num() == 1 && SaidRound.Num() == 1);
    TestTrue(TEXT("one that goes on that way stays, and so does one that names its wheels"), AlongX(Reversed, TEXT("grille")) < -100.0 && AlongX(Named, TEXT("grille")) > 100.0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledSequenceTest, "RealisticSensors.Thermal.Labelled.Sequence", TestFlags)
bool FRSThermalLabelledSequenceTest::RunTest(const FString& Parameters)
{
    FStreet S;
    AActor* Car = S.Car({ TEXT("RS_Seg=Car") });
    Car->GetRootComponent()->SetMobility(EComponentMobility::Movable);
    Car->SetActorLocation(FVector(5000, 0, 0));   // where the level has it; the sequence starts elsewhere

    ULevelSequence* const Sequence = NewObject<ULevelSequence>(GetTransientPackage());
    Sequence->Initialize();
    UMovieScene* const Scene = Sequence->GetMovieScene();
    const FFrameRate Ticks = Scene->GetTickResolution();
    const FFrameNumber End = (4.0 * Ticks).RoundToFrame();
    Scene->SetPlaybackRange(TRange<FFrameNumber>(0, End));
    const FGuid Binding = Scene->AddPossessable(TEXT("Car"), AActor::StaticClass());
    Sequence->BindPossessableObject(Binding, *Car, S.Lv.World);
    UMovieScene3DTransformTrack* const Track = Scene->AddTrack<UMovieScene3DTransformTrack>(Binding);
    UMovieScene3DTransformSection* const Section = Cast<UMovieScene3DTransformSection>(Track->CreateNewSection());
    Section->SetRange(TRange<FFrameNumber>::All());
    Track->AddSection(*Section);
    TArrayView<FMovieSceneDoubleChannel*> Channels = Section->GetChannelProxy().GetChannels<FMovieSceneDoubleChannel>();
    Channels[0]->AddLinearKey(0, 0.0);
    Channels[0]->AddLinearKey(End, 4.0 * Town_m_per_s * 100.0);
    for (const int32 Scale : { 6, 7, 8 }) { Channels[Scale]->SetDefault((TArray<double>{ 4.5, 1.8, 1.5 })[Scale - 6]); }

    ALevelSequenceActor* Player = nullptr;
    ULevelSequencePlayer* const Plays = ULevelSequencePlayer::CreateLevelSequencePlayer(S.Lv.World, Sequence, FMovieSceneSequencePlaybackSettings(), Player);
    if (!TestNotNull(TEXT("a player"), Plays)) { return false; }
    S.Thermal->RescanWorldForThermalTags();
    S.Step();
    Plays->Play();
    int32 First = INDEX_NONE;
    for (int32 i = 1; i <= 30; ++i)
    {
        S.Lv.World->Tick(LEVELTICK_All, 1.0f / 30.0f);   // sequences, then actors, then the subsystems
        if (First == INDEX_NONE && UseOf(Car)) { First = i; }
    }
    TestTrue(FString::Printf(TEXT("the sequence drives it (x %.1f cm)"), Car->GetActorLocation().X), FMath::IsWithin(Car->GetActorLocation().X, 900.0, 1200.0));
    TestTrue(FString::Printf(TEXT("a car a sequence drives is warm from its sixth step on (%d; tyre %.2f)"), First, WarmthOf(Car, TEXT("tyre_front_left"))),
        First == 6 && FMath::IsNearlyEqual(WarmthOf(Car, TEXT("tyre_front_left")), 12.0f, 0.05f));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledAttachedTest, "RealisticSensors.Thermal.Labelled.Attached", TestFlags)
bool FRSThermalLabelledAttachedTest::RunTest(const FString& Parameters)
{
    FStreet S;
    auto WheelOn = [&S](AActor* Body)
    {
        AActor* Wheel = S.Car({ TEXT("RS_Seg=Car") });
        Wheel->FindComponentByClass<UStaticMeshComponent>()->SetWorldScale3D(FVector(0.66, 0.2, 0.66));
        if (Body) { Wheel->AttachToActor(Body, FAttachmentTransformRules::KeepWorldTransform); }
        return Wheel;
    };
    AActor* Labelled = S.Car({ TEXT("RS_Seg=Car") });
    AActor* Tagged = S.Car({ TEXT("RS_ThermalUse=Car") });
    AActor* ByHand = S.Car({});
    UThermalUseComponent* const Hand = NewObject<UThermalUseComponent>(ByHand);
    Hand->Recipe = FName("Car");
    Hand->RegisterComponent();
    AActor* Mover = S.Car({});
    AActor* Rides = S.Car({ TEXT("RS_Seg=Car") });   // a whole car on an actor that only carries it along
    Rides->AttachToActor(Mover, FAttachmentTransformRules::KeepWorldTransform);
    AActor* const Wheels[] = { WheelOn(Labelled), WheelOn(Tagged), WheelOn(ByHand) };
    AActor* const Door = WheelOn(Wheels[0]);   // on a part of the car
    AActor* const Later = WheelOn(nullptr);
    S.Thermal->RescanWorldForThermalTags();
    S.Step();
    TestEqual(TEXT("watched: the body, the car that is carried, and the wheel that lies there alone"), S.Thermal->NumWatchedVehicles(), 3);
    Later->AttachToActor(Labelled, FAttachmentTransformRules::KeepWorldTransform);
    for (int32 i = 0; i < 20; ++i)   // a drive whose wheels do not roll: the actors they are on are what keeps them out
    {
        S.Drive({ Labelled, Tagged, ByHand, Mover }, Town_m_per_s, 0.1);
        for (const AActor* W : Wheels) { TestNull(TEXT("a wheel is no car"), UseOf(W)); }
        TestTrue(TEXT("...nor is what is on a wheel, or one that was put on afterwards"), !UseOf(Door) && !UseOf(Later));
    }
    TestTrue(TEXT("the body is, and so is the carried car"), UseOf(Labelled) && UseOf(Labelled)->IsByLabel() && UseOf(Rides) && UseOf(Rides)->IsByLabel());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledWatchedAgainTest, "RealisticSensors.Thermal.Labelled.WatchedAgain", TestFlags)
bool FRSThermalLabelledWatchedAgainTest::RunTest(const FString& Parameters)
{
    FStreet S;
    AActor* Tagged = S.Car({ TEXT("RS_Seg=Car"), TEXT("RS_ThermalUse=ElectricCar,speed=0") });
    AActor* Off = S.Car({ TEXT("RS_Seg=Car"), TEXT("RS_ThermalUse=off") });
    AActor* ByHand = S.Car({ TEXT("RS_Seg=Car") });
    UThermalUseComponent* const Hand = NewObject<UThermalUseComponent>(ByHand);
    Hand->Recipe = FName("Car");
    Hand->RegisterComponent();
    S.Thermal->RescanWorldForThermalTags();
    S.Step();
    TestEqual(TEXT("somebody has spoken for all three"), S.Thermal->NumWatchedVehicles(), 0);
    S.Thermal->ClearAllStageAuthoring(/*bThermalScene*/ true, /*bSensors*/ false, /*bOccluders*/ false, /*bAlsoStripTags*/ true, {});
    S.Step();
    TestEqual(TEXT("a stage's clear takes what they said: their labels count"), S.Thermal->NumWatchedVehicles(), 3);
    S.Drive({ Tagged, Off, ByHand }, Town_m_per_s, 0.7);
    for (const AActor* C : { Tagged, Off, ByHand }) { TestTrue(TEXT("...and they are warm once they drive"), UseOf(C) && UseOf(C)->IsByLabel()); }

    // ---- no thermal physics: the subsystem does not tick, and nothing piles up ----
    S.Thermal->bEnablePhysics = false;
    TestFalse(TEXT("it does not tick"), S.Thermal->IsTickable());
    TArray<AActor*> New;
    for (int32 i = 0; i < 20; ++i)
    {
        New.Add(S.Car({ TEXT("RS_Seg=Car") }));
        S.Recorder->NotifyActorMutated(New.Last());
        S.Recorder->DispatchPendingRescans();
    }
    TestEqual(TEXT("no actor is kept to be read"), S.Thermal->NumLabelsToRead(), 0);
    S.Thermal->bEnablePhysics = true;
    S.Step();
    TestEqual(TEXT("with the physics back, all of them are watched"), S.Thermal->NumWatchedVehicles(), 20);

    // ---- a recipe's labels edited in play ----
    TStrongObjectPtr<UThermalUseRecipes> Own(NewObject<UThermalUseRecipes>());
    FThermalUseRecipe& Lorry = Own->Recipes.AddDefaulted_GetRef();
    Lorry.Name = FName("Lorry");
    Lorry.Parts.AddDefaulted_GetRef().Spots.AddDefaulted_GetRef().Name = FName("cab");
    TGuardValue<FSoftObjectPath> With(GetMutableDefault<UThermalWorldSubsystem>()->UseRecipes, FSoftObjectPath(Own.Get()));
    AActor* Truck = S.Car({ TEXT("RS_Seg=Truck") });
    S.Step();
    S.Drive({ Truck }, Town_m_per_s, 0.7);
    TestNull(TEXT("no recipe stands for a truck"), UseOf(Truck));
    Lorry.ForLabels = { TEXT("Truck") };
    FPropertyChangedEvent Edited(UThermalUseRecipes::StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UThermalUseRecipes, Recipes)));
    Own->PostEditChangeProperty(Edited);
    S.Step();
    S.Drive({ Truck }, Town_m_per_s, 0.7);
    TestTrue(TEXT("one that is told so in play does, without another word"), UseOf(Truck) && UseOf(Truck)->Recipe == FName("Lorry"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledCoolsOffTest, "RealisticSensors.Thermal.Labelled.CoolsOff", TestFlags)
bool FRSThermalLabelledCoolsOffTest::RunTest(const FString& Parameters)
{
    FStreet S;
    AActor* Car = S.Car({ TEXT("RS_Seg=Car") });
    AActor* Tagged = S.Car({ TEXT("RS_Seg=Car"), TEXT("RS_ThermalUse=Car,parked=1") });
    S.Thermal->RescanWorldForThermalTags();
    S.Step();
    S.Drive({ Car }, Town_m_per_s, 1.0);
    TestEqual(TEXT("two in use"), S.Thermal->GetThermalUses().Num(), 2);
    S.Thermal->TimeOfDayRate_hours_per_sec = 10.0f;   // an hour a step
    S.Stand(1.3);
    TestTrue(FString::Printf(TEXT("some hours later it is not quite cold and has its line (%.3f)"), WarmthOf(Car, TEXT("bonnet_rear"))), UseOf(Car) && !UseOf(Car)->bEngineOn);
    S.Stand(6.0);
    TestTrue(TEXT("two days later it is as one that never drove"), !UseOf(Car) && S.Thermal->NumWatchedVehicles() == 1);
    TestTrue(TEXT("a tagged one keeps its line"), UseOf(Tagged) && S.Thermal->GetThermalUses().Num() == 1);
    S.Thermal->TimeOfDayRate_hours_per_sec = 0.0f;
    S.Drive({ Car }, Town_m_per_s, 0.7);
    TestTrue(TEXT("it drives again: it is warm again"), UseOf(Car) && FMath::IsNearlyEqual(WarmthOf(Car, TEXT("tyre_front_left")), 12.0f, 0.01f));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledPrintsTest, "RealisticSensors.Thermal.Labelled.Prints", TestFlags)
bool FRSThermalLabelledPrintsTest::RunTest(const FString& Parameters)
{
    FStreet S;
    AActor* HeatFirst = S.Car({ TEXT("RS_Seg=Car") });
    AActor* PrintFirst = S.Car({ TEXT("RS_Seg=Car") });
    PrintFirst->SetActorLocation(FVector(0, 1000, 0));
    S.Thermal->RescanWorldForThermalTags();
    S.Step();
    auto Touch = [&](AActor* Car)   // a hand on its roof, seen for a year
    {
        FThermalPrint P;
        P.Position = Car->GetActorLocation() + FVector(0, 0, 75);
        P.Normal = FVector::UpVector;
        P.Material = FName("Plaster");
        P.HalfLeft_s = 3.0e7f;
        FThermalPrintResult Result;
        FString Error;
        TestTrue(FString::Printf(TEXT("the roof is touched (%s)"), *Error), S.Thermal->AddThermalPrint(Car, P, Result, Error) && Result.bKept);
    };
    auto Drawn = [](const AActor* Car)
    {
        FIntPoint Out(0, 0);   // spots, prints
        if (UThermalUseComponent* const Use = UseOf(Car)) { for (const FDrawnSpot& D : Use->DrawnSpots([](FName) { return INDEX_NONE; })) { ++(D.bPrint ? Out.Y : Out.X); } }
        return Out;
    };

    Touch(PrintFirst);
    UThermalUseComponent* const Holder = UseOf(PrintFirst);
    TestTrue(TEXT("a print alone: no heat, and still watched"), Holder && !Holder->IsByLabel() && Drawn(PrintFirst) == FIntPoint(0, 1) && S.Thermal->NumWatchedVehicles() == 2);
    S.Drive({ HeatFirst, PrintFirst }, Town_m_per_s, 0.7);
    const int32 Spots = Drawn(HeatFirst).X;
    TestTrue(TEXT("print, then drive: the same component has both"), Spots > 0 && UseOf(PrintFirst) == Holder && Holder->IsByLabel() && Drawn(PrintFirst) == FIntPoint(Spots, 1)
        && FMath::IsNearlyEqual(WarmthOf(PrintFirst, TEXT("tyre_front_left")), 12.0f, 0.01f));
    Touch(HeatFirst);
    TestTrue(TEXT("drive, then print: both"), UseOf(HeatFirst)->IsByLabel() && Drawn(HeatFirst) == FIntPoint(Spots, 1) && FMath::IsNearlyEqual(WarmthOf(HeatFirst, TEXT("tyre_front_left")), 12.0f, 0.01f));

    S.Thermal->TimeOfDayRate_hours_per_sec = 10.0f;
    S.Stand(7.5);
    S.Thermal->TimeOfDayRate_hours_per_sec = 0.0f;
    for (AActor* C : { HeatFirst, PrintFirst })
    {
        TestTrue(TEXT("cold again: the print stays, and the car is watched"), UseOf(C) && !UseOf(C)->IsByLabel() && Drawn(C) == FIntPoint(0, 1));
    }
    TestEqual(TEXT("...both"), S.Thermal->NumWatchedVehicles(), 2);
    S.Drive({ HeatFirst, PrintFirst }, Town_m_per_s, 0.7);
    for (AActor* C : { HeatFirst, PrintFirst }) { TestTrue(TEXT("warm again, with its print"), Drawn(C) == FIntPoint(Spots, 1) && UseOf(C)->IsByLabel()); }
    S.Thermal->ClearThermalPrints();
    for (AActor* C : { HeatFirst, PrintFirst }) { TestTrue(TEXT("the print wiped off: the heat stays"), Drawn(C) == FIntPoint(Spots, 0) && UseOf(C)->IsByLabel()); }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalLabelledPooledTest, "RealisticSensors.Thermal.Labelled.Pooled", TestFlags)
bool FRSThermalLabelledPooledTest::RunTest(const FString& Parameters)
{
    FStreet S;
    AActor* Car = S.Car({ TEXT("RS_Seg=Car") });
    AActor* Unused = S.Car({ TEXT("RS_Seg=Car") });
    S.Thermal->RescanWorldForThermalTags();
    S.Step();
    auto PutAway = [&](AActor* C) { C->SetActorHiddenInGame(true); C->SetActorLocation(FVector(0, 0, -100000)); S.Step(); };
    auto TakeOut = [&](AActor* C, const FVector& At) { C->SetActorLocation(At); C->SetActorHiddenInGame(false); S.Step(); };

    for (int32 i = 0; i < 10; ++i) { PutAway(Unused); TakeOut(Unused, FVector(500.0 * i, 0, 0)); }
    TestNull(TEXT("one that is taken out and put away, and never drives, is as unused"), UseOf(Unused));

    S.Drive({ Car }, Town_m_per_s, 1.0);
    TestTrue(TEXT("on its first trip it is warm"), UseOf(Car) && UseOf(Car)->GetSpeed_kmh() > 39.0f);
    PutAway(Car);
    TestTrue(TEXT("put away it stands: the jump is no speed"), UseOf(Car) && UseOf(Car)->GetSpeed_kmh() == 0.0f);
    TakeOut(Car, FVector(3000, 0, 0));
    TestTrue(TEXT("used again at once it has the warmth it had, its engine idling"), UseOf(Car) && UseOf(Car)->bEngineOn && FMath::IsNearlyEqual(WarmthOf(Car, TEXT("tyre_front_left")), 12.0f, 0.01f));
    PutAway(Car);
    S.Thermal->TimeOfDayRate_hours_per_sec = 10.0f;
    S.Stand(7.5);
    S.Thermal->TimeOfDayRate_hours_per_sec = 0.0f;
    TakeOut(Car, FVector(-3000, 0, 0));
    TestTrue(TEXT("used again two days later it is cold and watched"), !UseOf(Car) && S.Thermal->NumWatchedVehicles() == 2);
    S.Drive({ Car }, Town_m_per_s, 0.7);
    TestTrue(TEXT("...and warm when it drives"), UseOf(Car) && FMath::IsNearlyEqual(WarmthOf(Car, TEXT("tyre_front_left")), 12.0f, 0.01f));
    return true;
}

#endif   // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
