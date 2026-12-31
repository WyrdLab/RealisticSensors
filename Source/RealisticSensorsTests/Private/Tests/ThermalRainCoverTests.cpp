// ThermalRainCoverTests.cpp — the map of what the rain does not reach (RS ADR-0066).
//
//   .Axes — a view straight down has no azimuth: its axes are a camera's all the same, and a point lands where it stands.
//   .WhenItIsDrawn — at once, every 5 simulated minutes of rain, and when the view leaves its footprint; after the rain it stays.
//   .WhatMoves — what moves is left out and asks no cover; what was taken for parked and drives off is taken out; a car that stood
//     through the shower stays in the map when it has gone.
//   .WhatHasStood — a map in turn leaves out what moved in the last 5 minutes alone: a car parked for hours between two showers is
//     in it, and so is one that was put somewhere before the clock was marched; with speed it is left out.
//   .WrongInTheDry — the first picture comes after the rain, and a car that says nothing of its speed drives through it.
//   .SunsOfAnother — a sensor that draws rain takes pictures between those of one that remembers suns, whose past is what it is
//     without the first.
//   .WhoHoldsTheRoom — past suns and rain cover hold the table's room each alone and both together, each in squares of its own, and
//     one of them going leaves the other's maps as they are.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.RainCover; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"   // GetThermalPresetProperties
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalShadowHistory.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Thermal/ThermalBranchTable.h"
#include "Thermal/ThermalLevelKeys.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace RsRainCoverTest
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** An afternoon in the rain over a concrete yard, with a sensor's view of it from 5 m above. */
    struct FYard
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = nullptr;
        UThermalClimateProfile* Profile = nullptr;
        USceneCaptureComponent2D* View = nullptr;
        URsThermalShadowHistory* History = nullptr;
        TMap<TObjectKey<UPrimitiveComponent>, TWeakObjectPtr<UPrimitiveComponent>> Components;

        FYard()
        {
            Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
            Profile = NewObject<UThermalClimateProfile>(Fx.World);
            Profile->PrecipitationRate_mm_per_h = 5.0f;
            Subsys->DefaultClimateProfile = Profile;
            AActor* const Rig = Fx.World->SpawnActor<AActor>();
            UThermalObjectComponent* const Source = NewObject<UThermalObjectComponent>(Rig);
            Source->Shape = EThermalSourceShape::Directional;
            Source->Temperature_C = 5500.0f;
            Source->bSkipDynamics = true;
            Rig->AddInstanceComponent(Source);
            Source->RegisterComponent();
            URsSunDriverComponent* const Sun = NewObject<URsSunDriverComponent>(Rig);
            Sun->bEnabled = true;
            Rig->AddInstanceComponent(Sun);
            Sun->RegisterComponent();
            Subsys->SetTimeOfDayHours(15.0f);
            Sun->ApplyHour(15.0f);   // so that the sun was up at each time a past of 7.7 hours is kept for
            View = NewView();
            View->SetWorldLocationAndRotation(FVector(0, 0, 500), FRotator(-90, 0, 0));
            Subsys->RegisterLevel(RS::Thermal::MakeTypeKey(FName(TEXT("RainCoverGround"))),
                                  GetThermalPresetProperties(EThermalMaterialPreset::Concrete), FVector::ZeroVector);
            Subsys->ColdStartLevels();
            History = Subsys->JoinRainCover(*View);
        }

        USceneCaptureComponent2D* NewView()
        {
            USceneCaptureComponent2D* const New = NewObject<USceneCaptureComponent2D>(Fx.HostActor);
            New->bCaptureEveryFrame = false;
            New->RegisterComponent();
            return New;
        }

        void Run(const double Minutes) { Subsys->AdvanceSeconds(Minutes * 60.0, 30.0f); }

        /** One capture's part in the cover.
         *  @return The map's number, 0 without one. */
        uint32 Capture()
        {
            History->Follow(*Subsys, Components);
            History->KeepCover(*Subsys, *View, nullptr);
            return History->GetCover() ? History->GetCover()->Id : 0;
        }

        int32 NumLeftOut() const { return History->GetCover() ? History->GetCover()->NumHidden : -1; }

        template <class TMesh>
        TMesh* Add(const FVector& At)
        {
            AActor* const Actor = Fx.World->SpawnActor<AActor>();
            TMesh* const Mesh = NewObject<TMesh>(Actor);
            Mesh->SetMobility(EComponentMobility::Movable);
            Actor->SetRootComponent(Mesh);
            Mesh->RegisterComponent();
            Mesh->SetWorldLocation(At);
            Components.Add(Mesh, Mesh);
            return Mesh;
        }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalRainCoverAxesTest, "RealisticSensors.Thermal.RainCover.Axes", RsRainCoverTest::TestFlags)
bool FRSThermalRainCoverAxesTest::RunTest(const FString& Parameters)
{
    using namespace RsRainCoverTest;
    FYard S;
    S.Capture();
    const FThermalPastMap* const Map = S.History->GetCover();
    if (!TestNotNull(TEXT("a map"), Map)) { return false; }
    TestTrue(TEXT("it looks down"), Map->Forward.Equals(FVector(0, 0, -1), 1.0e-6));
    TestTrue(TEXT("its right is world Y"), Map->Right.Equals(FVector(0, 1, 0), 1.0e-6));
    TestTrue(TEXT("its up is world X"), Map->Up.Equals(FVector(1, 0, 0), 1.0e-6));

    // 1 m along X and 2 m along Y of its middle, 3 m above it: 200 cm are 9.752 texels to the right, 100 cm are 4.876 up. The depth
    // counts from 605 m above the middle, less the one texel of 20.508 cm that a lookup allows.
    RS::Thermal::Branch::FLine Line;
    RS::Thermal::Branch::PackRainCover(Line, Map->Center, Map->Right, Map->Up, Map->Forward, UThermalWorldSubsystem::SunShadowOrthoWidth,
                                       UThermalWorldSubsystem::SunShadowReach, URsThermalShadowHistory::TileTexels);
    auto Read = [&Line](int32 Texel, const FVector& Off)
    {
        const float* const V = &Line.V[Texel * 4];
        return static_cast<float>(V[0] * Off.X + V[1] * Off.Y + V[2] * Off.Z + V[3]);
    };
    const FVector Off(100.0, 200.0, 300.0);
    TestEqual(TEXT("its texel along"), Read(114, Off), 521.75238f, 1.0e-3f);
    TestEqual(TEXT("its texel down"), Read(115, Off), 507.12381f, 1.0e-3f);
    TestEqual(TEXT("its depth"), Read(116, Off), 60179.492f, 0.02f);
    TestTrue(TEXT("counted from the map's middle"), FVector(Line.V[452], Line.V[453], Line.V[454]).Equals(Map->Center, 0.01));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalRainCoverWhenItIsDrawnTest, "RealisticSensors.Thermal.RainCover.WhenItIsDrawn", RsRainCoverTest::TestFlags)
bool FRSThermalRainCoverWhenItIsDrawnTest::RunTest(const FString& Parameters)
{
    using namespace RsRainCoverTest;
    FYard S;
    const uint32 First = S.Capture();
    TestTrue(TEXT("at once"), First != 0);
    TestEqual(TEXT("not again while the clock stands"), S.Capture(), First);
    S.Run(4.0);
    TestEqual(TEXT("not after 4 minutes"), S.Capture(), First);
    S.Run(1.0);
    const uint32 Second = S.Capture();
    TestTrue(TEXT("after 5"), Second > First);

    S.View->SetWorldLocation(FVector(4000, 0, 500));
    TestEqual(TEXT("40 m on, still in the inner half of the 210 m"), S.Capture(), Second);
    S.View->SetWorldLocation(FVector(6000, 0, 500));
    const uint32 Moved = S.Capture();
    TestTrue(TEXT("60 m on: drawn around the view"), Moved > Second);
    TestEqual(TEXT("and that is where it stands"), S.History->GetCover()->Center.X, 6000.0, 1.0);
    S.Run(4.0);
    TestEqual(TEXT("out of turn: the next is due when it was"), S.Capture(), Moved);
    S.Run(1.0);
    const uint32 Last = S.Capture();
    TestTrue(TEXT("5 minutes after the last in turn"), Last > Moved);

    S.Profile->PrecipitationRate_mm_per_h = 0.0f;
    for (int32 i = 0; i < 6; ++i)
    {
        S.Run(10.0);
        TestEqual(*FString::Printf(TEXT("%d minutes after the rain: as it was"), 10 * (i + 1)), S.Capture(), Last);
    }
    TestTrue(TEXT("precondition: the yard is still drying"), S.Subsys->HasWetLevels() && !S.Subsys->IsWettingLevels());
    S.View->SetWorldLocation(FVector(0, 0, 500));
    const uint32 Elsewhere = S.Capture();
    TestTrue(TEXT("another place: drawn for it"), Elsewhere > Last);
    S.Profile->PrecipitationRate_mm_per_h = 5.0f;
    S.Run(1.0);
    TestTrue(TEXT("it rains again: drawn at once"), S.Capture() > Elsewhere);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalRainCoverWhatMovesTest, "RealisticSensors.Thermal.RainCover.WhatMoves", RsRainCoverTest::TestFlags)
bool FRSThermalRainCoverWhatMovesTest::RunTest(const FString& Parameters)
{
    using namespace RsRainCoverTest;
    FYard S;
    UStaticMeshComponent* const Parked = S.Add<UStaticMeshComponent>(FVector(0, 0, 0));
    UStaticMeshComponent* const Passing = S.Add<UStaticMeshComponent>(FVector(500, 0, 0));
    USkeletalMeshComponent* const Walker = S.Add<USkeletalMeshComponent>(FVector(900, 0, 0));
    Walker->AnimScriptInstance = NewObject<UAnimSingleNodeInstance>(Walker);
    const uint32 First = S.Capture();
    TestEqual(TEXT("the first map: only the animated one is left out"), S.NumLeftOut(), 1);
    TestTrue(TEXT("which asks no cover"), S.History->HasMovedSinceCover(*Walker));
    TestFalse(TEXT("the others do"), S.History->HasMovedSinceCover(*Passing) || S.History->HasMovedSinceCover(*Parked));

    // Taken for parked, and off at once.
    S.Run(0.5);
    Passing->SetWorldLocation(FVector(700, 0, 0));
    const uint32 Without = S.Capture();
    TestTrue(TEXT("the first map held it: drawn again"), Without > First);
    TestEqual(TEXT("without it"), S.NumLeftOut(), 2);
    TestTrue(TEXT("it asks no cover"), S.History->HasMovedSinceCover(*Passing));
    TestFalse(TEXT("no sensor remembers suns: it has no past there"), S.History->IsMovedReceiver(*Passing));
    Passing->SetWorldLocation(FVector(900, 0, 0));
    TestEqual(TEXT("driving on asks for nothing new"), S.Capture(), Without);

    S.Run(5.0);
    TestTrue(TEXT("the next in turn"), S.Capture() > Without);
    TestEqual(TEXT("still without it"), S.NumLeftOut(), 2);
    S.Run(5.0);
    const uint32 Last = S.Capture();
    TestEqual(TEXT("it has stood since: in the map"), S.NumLeftOut(), 1);
    TestFalse(TEXT("and asks it"), S.History->HasMovedSinceCover(*Passing));

    // The shower ends, and the car that stood through it leaves.
    S.Profile->PrecipitationRate_mm_per_h = 0.0f;
    S.Run(5.0);
    Parked->SetWorldLocation(FVector(0, 3000, 0));
    TestEqual(TEXT("the map keeps the dry patch"), S.Capture(), Last);
    TestTrue(TEXT("the car itself was rained on, wherever it stands now"), S.History->HasMovedSinceCover(*Parked));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalRainCoverWhatHasStoodTest, "RealisticSensors.Thermal.RainCover.WhatHasStood", RsRainCoverTest::TestFlags)
bool FRSThermalRainCoverWhatHasStoodTest::RunTest(const FString& Parameters)
{
    using namespace RsRainCoverTest;
    FYard S;
    UStaticMeshComponent* const Car = S.Add<UStaticMeshComponent>(FVector(0, 0, 0));
    S.Capture();
    S.Run(5.0);
    S.Capture();
    S.Profile->PrecipitationRate_mm_per_h = 0.0f;
    S.Run(5.0);
    Car->SetWorldLocation(FVector(3000, 0, 0));
    S.Capture();
    for (int32 i = 0; i < 12; ++i) { S.Run(5.0); S.Capture(); }
    TestTrue(TEXT("an hour in the dry: the map still knows it elsewhere"), S.History->HasMovedSinceCover(*Car));

    // The second shower.
    S.Profile->PrecipitationRate_mm_per_h = 5.0f;
    const uint32 Between = S.History->GetCover()->Id;
    S.Run(1.0);
    TestTrue(TEXT("precondition: a new map at once"), S.Capture() > Between);
    TestEqual(TEXT("it has stood for an hour: in the map"), S.NumLeftOut(), 0);
    TestFalse(TEXT("and asks it"), S.History->HasMovedSinceCover(*Car));

    // Put somewhere else, and the clock marched on an hour with no picture in between.
    Car->SetWorldLocation(FVector(0, 3000, 0));
    S.Run(60.0);
    S.Capture();
    TestEqual(TEXT("nobody saw when: it stands, so it is in the map"), S.NumLeftOut(), 0);
    Car->SetWorldLocation(FVector(0, 0, 0));
    Car->ComponentVelocity = FVector(500.0, 0.0, 0.0);
    S.Run(60.0);
    S.Capture();
    TestEqual(TEXT("with speed it is passing: left out"), S.NumLeftOut(), 1);
    Car->ComponentVelocity = FVector::ZeroVector;

    // The same where the first map comes with the march, and a sensor that remembers suns knew the car before.
    S.Subsys->JoinShadowHistory(*S.NewView());
    S.Subsys->LeaveRainCover(*S.View);
    S.History->Follow(*S.Subsys, S.Components);
    Car->SetWorldLocation(FVector(2000, 0, 0));
    S.Run(60.0);
    S.Subsys->JoinRainCover(*S.View);
    S.Capture();
    TestEqual(TEXT("a first map after a march holds it too"), S.NumLeftOut(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalRainCoverWrongInTheDryTest, "RealisticSensors.Thermal.RainCover.WrongInTheDry", RsRainCoverTest::TestFlags)
bool FRSThermalRainCoverWrongInTheDryTest::RunTest(const FString& Parameters)
{
    using namespace RsRainCoverTest;
    FYard S;
    UStaticMeshComponent* const Car = S.Add<UStaticMeshComponent>(FVector(0, 0, 0));
    S.Profile->PrecipitationRate_mm_per_h = 0.0f;
    S.Run(1.0);
    TestTrue(TEXT("precondition: wet, and no rain"), S.Subsys->HasWetLevels() && !S.Subsys->IsWettingLevels());
    const uint32 First = S.Capture();
    TestEqual(TEXT("taken for parked"), S.NumLeftOut(), 0);
    S.Run(0.5);
    Car->SetWorldLocation(FVector(500, 0, 0));
    const uint32 Without = S.Capture();
    TestTrue(TEXT("it drove through the picture: drawn again"), Without > First);
    TestEqual(TEXT("without it"), S.NumLeftOut(), 1);
    S.Run(0.5);
    Car->SetWorldLocation(FVector(1000, 0, 0));
    TestEqual(TEXT("and that is that"), S.Capture(), Without);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalRainCoverSunsOfAnotherTest, "RealisticSensors.Thermal.RainCover.SunsOfAnother", RsRainCoverTest::TestFlags)
bool FRSThermalRainCoverSunsOfAnotherTest::RunTest(const FString& Parameters)
{
    using namespace RsRainCoverTest;
    // Two hours between the pictures of the sensor that remembers: too long to have seen the sun go by, so it assumes its past anew.
    auto AgesAfterTwoHours = [](const bool bRainBetween)
    {
        FYard S;
        S.Subsys->JoinShadowHistory(*S.NewView());
        if (!bRainBetween) { S.Subsys->LeaveRainCover(*S.View); }
        S.History->Follow(*S.Subsys, S.Components);
        S.History->Keep(*S.Subsys, *S.View, nullptr);
        for (int32 i = 0; i < 12; ++i)
        {
            S.Run(10.0);
            if (bRainBetween) { S.Capture(); }
        }
        S.History->Follow(*S.Subsys, S.Components);
        S.History->Keep(*S.Subsys, *S.View, nullptr);
        TArray<int32> Ages_min;
        for (const FThermalPastMap& M : S.History->GetMaps()) { Ages_min.Add(FMath::RoundToInt32((S.Subsys->GetThermalSeconds() - M.Seconds) / 60.0)); }
        return Ages_min;
    };
    const TArray<int32> Assumed = { 5, 12, 22, 35, 55, 80, 115, 165, 235, 330, 460 };
    TestTrue(TEXT("alone: assumed anew"), AgesAfterTwoHours(false) == Assumed);
    TestTrue(TEXT("with the other's pictures every 10 minutes between: the same"), AgesAfterTwoHours(true) == Assumed);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalRainCoverWhoHoldsTheRoomTest, "RealisticSensors.Thermal.RainCover.WhoHoldsTheRoom", RsRainCoverTest::TestFlags)
bool FRSThermalRainCoverWhoHoldsTheRoomTest::RunTest(const FString& Parameters)
{
    using namespace RsRainCoverTest;
    using namespace RS::Thermal::Branch;
    UTextureRenderTarget2D* const Table = LoadObject<UTextureRenderTarget2D>(nullptr, ValuesPath);
    if (!TestNotNull(TEXT("the table asset"), Table)) { return false; }
    {
        FYard S;
        const uint32 Alone = S.Capture();
        TestTrue(TEXT("rain alone: a map"), Alone != 0);
        TestEqual(TEXT("in a table with room for it"), Table->SizeX, URsThermalShadowHistory::WideColumns);
        TestEqual(TEXT("no past sun is kept for it"), S.History->GetMaps().Num(), 0);

        // A second sensor remembers the sun.
        USceneCaptureComponent2D* const Other = S.NewView();
        TestTrue(TEXT("one holder for both"), S.Subsys->JoinShadowHistory(*Other) == S.History);
        TestEqual(TEXT("the cover stays"), S.Capture(), Alone);
        S.History->Keep(*S.Subsys, *S.View, nullptr);
        TSet<int32> Squares = { S.History->GetCover()->Slot };
        for (const FThermalPastMap& M : S.History->GetMaps()) { Squares.Add(M.Slot); }
        TestEqual(TEXT("eleven past suns"), S.History->GetMaps().Num(), 11);
        TestTrue(TEXT("twelve squares, none of them twice"), Squares.Num() == 12 && !Squares.Contains(-1));
        TestEqual(TEXT("the cover in the last"), S.History->GetCover()->Slot, 11);

        // The rain's sensor goes, and comes again.
        const uint32 Sun = S.History->GetMaps()[0].Id;
        S.Subsys->LeaveRainCover(*S.View);
        TestNull(TEXT("no cover"), S.History->GetCover());
        TestTrue(TEXT("the suns stay"), S.Subsys->GetShadowHistory() == S.History && S.History->GetMaps().Num() == 11 && S.History->GetMaps()[0].Id == Sun);
        TestEqual(TEXT("and their room"), Table->SizeX, URsThermalShadowHistory::WideColumns);
        S.Subsys->JoinRainCover(*S.View);
        const uint32 Again = S.Capture();
        TestTrue(TEXT("a new cover"), Again > Alone);

        // The sun's goes.
        S.Subsys->LeaveShadowHistory(*Other);
        TestEqual(TEXT("no past suns"), S.History->GetMaps().Num(), 0);
        TestEqual(TEXT("the cover stays as it is"), S.Capture(), Again);
        S.Subsys->LeaveRainCover(*S.View);
        TestNull(TEXT("the last one gone: no holder"), S.Subsys->GetShadowHistory());
        TestEqual(TEXT("and its memory given back"), Table->SizeX, TableColumns);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
