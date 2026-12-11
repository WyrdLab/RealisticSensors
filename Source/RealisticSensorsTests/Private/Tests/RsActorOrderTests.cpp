// RsActorOrderTests.cpp — the load-order-independent actor order (Utilities/RsActorOrder.h):
// segmentation ids and the TrackedActors order follow actor name, then level, not the
// order the level loaded its actors in (which, with external actors, moves when the map moves).
//
//   ActorOrder.CaseOnlyBreaksATie       "apple" < "Bee": name and level are compared ignoring case
//                                       first (a packaged build's FName spelling is load-order
//                                       dependent); keys that differ only in case still order one way
//                                       every time, by the case-sensitive tie-breaks ("A" < "a")
//   ActorOrder.LevelBreaksANameTie      one name in two levels sorts by the level's name; the name
//                                       decides first
//   ActorOrder.KeyIsTheLevelsMapName    KeyOf's level is the short name of the actor's LEVEL's
//                                       package, also when the actor has an external package of its own
//   ActorOrder.EqualKeysKeepInputOrder  equal keys keep their input order (a stable sort; TArray::Sort
//                                       is not one)
//   ActorOrder.SegIdsIgnoreSpawnOrder   the same named actors spawned in two orders get the same
//                                       actor and instance ids from AssignInstanceIDs
//   ActorOrder.TrackedOrderIgnoresSpawnOrder
//                                       ...and the same TrackedActors order from DiscoverTaggedActors

#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Control/SensorWorldSubsystem.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "Utilities/RsActorOrder.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FRsActorOrderKey Key(const TCHAR* Name, const TCHAR* Level)
    {
        FRsActorOrderKey K;
        K.Name = Name;
        K.Level = Level;
        return K;
    }

    /** Positions as "1,0,2", so a failure prints both orders. */
    FString Join(const TArray<int32>& Positions)
    {
        return FString::JoinBy(Positions, TEXT(","), [](int32 P) { return FString::FromInt(P); });
    }

    /** Three actor names whose case-blind order (apple, Bee, cat) differs from their byte order
     *  (Bee, apple, cat), so a case-sensitive primary key fails the expected ids too. Not names that
     *  differ only in case: FName compares without case, so one level cannot hold both. */
    const TCHAR* const SortedNames[] = { TEXT("Ord_apple"), TEXT("Ord_Bee"), TEXT("Ord_cat") };

    /** The two spawn orders: neither is the sorted one. */
    const TArray<const TCHAR*> SpawnOrders[] = {
        { TEXT("Ord_apple"), TEXT("Ord_cat"), TEXT("Ord_Bee") },
        { TEXT("Ord_cat"), TEXT("Ord_Bee"), TEXT("Ord_apple") },
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorOrderCaseTieTest,
    "RealisticSensors.ActorOrder.CaseOnlyBreaksATie", TestFlags)

bool FRSActorOrderCaseTieTest::RunTest(const FString& Parameters)
{
    // The primary keys ignore case.
    TestTrue(TEXT("\"apple\" < \"Bee\" (not byte order, where 'B' < 'a')"),
        FRsActorOrder::Less(Key(TEXT("apple"), TEXT("L")), Key(TEXT("Bee"), TEXT("L"))));
    TestFalse(TEXT("not \"Bee\" < \"apple\""), FRsActorOrder::Less(Key(TEXT("Bee"), TEXT("L")), Key(TEXT("apple"), TEXT("L"))));
    TestTrue(TEXT("the level ignores case before the name's case decides: x/Alpha < X/beta"),
        FRsActorOrder::Less(Key(TEXT("x"), TEXT("Alpha")), Key(TEXT("X"), TEXT("beta"))));

    // Keys that differ only in case: the case-sensitive tie-breaks, name first, then level.
    TestTrue(TEXT("\"A\" < \"a\""), FRsActorOrder::Less(Key(TEXT("A"), TEXT("L")), Key(TEXT("a"), TEXT("L"))));
    TestFalse(TEXT("not \"a\" < \"A\""), FRsActorOrder::Less(Key(TEXT("a"), TEXT("L")), Key(TEXT("A"), TEXT("L"))));
    TestTrue(TEXT("the name's case before the level's: X/map < x/Map"),
        FRsActorOrder::Less(Key(TEXT("X"), TEXT("map")), Key(TEXT("x"), TEXT("Map"))));
    TestTrue(TEXT("one name: the level's case decides: X/Map < X/map"),
        FRsActorOrder::Less(Key(TEXT("X"), TEXT("Map")), Key(TEXT("X"), TEXT("map"))));
    TestFalse(TEXT("a key is not less than itself"), FRsActorOrder::Less(Key(TEXT("a"), TEXT("L")), Key(TEXT("a"), TEXT("L"))));

    // Deterministic whatever the input order.
    TestEqual(TEXT("a, B, A, b sort to A, a, B, b"),
        Join(FRsActorOrder::Order({ Key(TEXT("a"), TEXT("L")), Key(TEXT("B"), TEXT("L")), Key(TEXT("A"), TEXT("L")), Key(TEXT("b"), TEXT("L")) })),
        FString(TEXT("2,0,1,3")));
    TestEqual(TEXT("b, A, B, a sort to A, a, B, b"),
        Join(FRsActorOrder::Order({ Key(TEXT("b"), TEXT("L")), Key(TEXT("A"), TEXT("L")), Key(TEXT("B"), TEXT("L")), Key(TEXT("a"), TEXT("L")) })),
        FString(TEXT("1,3,2,0")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorOrderKeyOfTest,
    "RealisticSensors.ActorOrder.KeyIsTheLevelsMapName", TestFlags)

bool FRSActorOrderKeyOfTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    AActor* Subject = RsNameTestHelpers::SpawnActor(Fx.World, TEXT("Key_Subject"), nullptr);
    if (!TestTrue(TEXT("precondition: the actor has a level"), Subject && Subject->GetLevel())) { return false; }
    const FString LevelMap = FPackageName::GetShortName(Subject->GetLevel()->GetOutermost()->GetName());

    FRsActorOrderKey K = FRsActorOrder::KeyOf(*Subject);
    TestEqual(TEXT("the name is GetName()"), K.Name, Subject->GetName());
    TestEqual(TEXT("the level is the short name of the level's package"), K.Level, LevelMap);

    // As one file per actor gives it: an external package of its own, named for a hash of its path.
    UPackage* External = CreatePackage(TEXT("/Temp/__ExternalActors__/RsActorOrderKeyTest/0A/1B/HASHEDACTORFILE"));
    Subject->SetExternalPackage(External);
    TestTrue(TEXT("precondition: the actor's own outermost is now that package"), Subject->GetOutermost() == External);
    K = FRsActorOrder::KeyOf(*Subject);
    TestEqual(TEXT("...and the level is still the level's map, not the actor's package"), K.Level, LevelMap);
    Subject->SetExternalPackage(nullptr);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorOrderLevelTieTest,
    "RealisticSensors.ActorOrder.LevelBreaksANameTie", TestFlags)

bool FRSActorOrderLevelTieTest::RunTest(const FString& Parameters)
{
    TestTrue(TEXT("one name: the level decides (Alpha < Beta)"),
        FRsActorOrder::Less(Key(TEXT("X"), TEXT("Alpha")), Key(TEXT("X"), TEXT("Beta"))));
    TestFalse(TEXT("one name: not Beta < Alpha"),
        FRsActorOrder::Less(Key(TEXT("X"), TEXT("Beta")), Key(TEXT("X"), TEXT("Alpha"))));
    TestTrue(TEXT("the name decides first (A/Zeta < B/Alpha)"),
        FRsActorOrder::Less(Key(TEXT("A"), TEXT("Zeta")), Key(TEXT("B"), TEXT("Alpha"))));

    const TArray<int32> Order = FRsActorOrder::Order({ Key(TEXT("X"), TEXT("Beta")), Key(TEXT("X"), TEXT("Alpha")), Key(TEXT("W"), TEXT("Zeta")) });
    TestEqual(TEXT("X/Beta, X/Alpha, W/Zeta sort to W/Zeta, X/Alpha, X/Beta"), Join(Order), FString(TEXT("2,1,0")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorOrderStableTest,
    "RealisticSensors.ActorOrder.EqualKeysKeepInputOrder", TestFlags)

bool FRSActorOrderStableTest::RunTest(const FString& Parameters)
{
    // Many equal keys, interleaved, past the size an introsort hands to its insertion sort: an
    // unstable sort reorders them.
    constexpr int32 Count = 200;
    constexpr int32 Distinct = 5;
    TArray<FRsActorOrderKey> Keys;
    for (int32 Index = 0; Index < Count; ++Index)
    {
        const int32 Group = (Index * 7) % Distinct;
        Keys.Add(Key(*FString::Printf(TEXT("K%d"), Distinct - 1 - Group), TEXT("L")));
    }

    // Expected: the groups in name order (K0 .. K4), each group's positions ascending.
    TArray<int32> Expected;
    for (int32 Name = 0; Name < Distinct; ++Name)
    {
        const FString Wanted = FString::Printf(TEXT("K%d"), Name);
        for (int32 Index = 0; Index < Count; ++Index)
        {
            if (Keys[Index].Name == Wanted) { Expected.Add(Index); }
        }
    }
    TestEqual(TEXT("sorted by key; equal keys in input order"), Join(FRsActorOrder::Order(Keys)), Join(Expected));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorOrderSegIdsTest,
    "RealisticSensors.ActorOrder.SegIdsIgnoreSpawnOrder", TestFlags)

bool FRSActorOrderSegIdsTest::RunTest(const FString& Parameters)
{
    // Per spawn order: actor name -> (actor id, its instance ids).
    TArray<TMap<FString, TPair<uint32, TArray<uint32>>>> Ids;
    for (int32 Run = 0; Run < UE_ARRAY_COUNT(SpawnOrders); ++Run)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        for (const TCHAR* Name : SpawnOrders[Run])
        {
            RsNameTestHelpers::SpawnActor<AStaticMeshActor>(Fx.World, Name, nullptr, { TEXT("RS_Seg=7") });
        }

        const FString Dir = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
            TEXT("RealisticSensorsTests"), TEXT("ActorOrder"), FString::Printf(TEXT("instances_%d"), Run));
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
        USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
        Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Seg->GetCommonSettings().OutputPath = Dir;   // absolute; nothing lands in the recordings root
        Seg->Config.bEnableInstanceOutput = true;
        Seg->ImageWidth = 64;
        Seg->ImageHeight = 64;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        ISensorInterface* Lifecycle = Seg;
        Lifecycle->InitializeSensor();   // runs AssignInstanceIDs (instance output on)

        TMap<FString, TPair<uint32, TArray<uint32>>>& ByName = Ids.AddDefaulted_GetRef();
        for (const TPair<uint32, FSegActorInfo>& Pair : Seg->ActorMap)
        {
            ByName.Add(Pair.Value.ActorName, TPair<uint32, TArray<uint32>>(Pair.Key, Pair.Value.InstanceIDs));
        }
        Lifecycle->ShutdownSensor();
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    }

    for (int32 Run = 0; Run < Ids.Num(); ++Run)
    {
        TestEqual(FString::Printf(TEXT("spawn order %d: three actors have ids"), Run), Ids[Run].Num(), 3);
        for (int32 Rank = 0; Rank < UE_ARRAY_COUNT(SortedNames); ++Rank)
        {
            const TPair<uint32, TArray<uint32>>* Got = Ids[Run].Find(SortedNames[Rank]);
            if (!TestNotNull(FString::Printf(TEXT("spawn order %d: %s has an actor id"), Run, SortedNames[Rank]), Got))
            {
                continue;
            }
            TestEqual(FString::Printf(TEXT("spawn order %d: %s's actor id follows the name order"), Run, SortedNames[Rank]),
                static_cast<int32>(Got->Key), Rank + 1);
            TestEqual(FString::Printf(TEXT("spawn order %d: %s has one instance"), Run, SortedNames[Rank]),
                Got->Value.Num(), 1);
            if (Run > 0)
            {
                const TPair<uint32, TArray<uint32>>* First = Ids[0].Find(SortedNames[Rank]);
                TestTrue(FString::Printf(TEXT("%s: the same actor and instance ids in both spawn orders"), SortedNames[Rank]),
                    First && First->Key == Got->Key && First->Value == Got->Value);
            }
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSActorOrderTrackedTest,
    "RealisticSensors.ActorOrder.TrackedOrderIgnoresSpawnOrder", TestFlags)

bool FRSActorOrderTrackedTest::RunTest(const FString& Parameters)
{
    const FString Expected = FString::JoinBy(SortedNames, TEXT(","), [](const TCHAR* Name) { return FString(Name); });
    for (int32 Run = 0; Run < UE_ARRAY_COUNT(SpawnOrders); ++Run)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
        if (!WS) { return false; }
        for (const TCHAR* Name : SpawnOrders[Run])
        {
            RsNameTestHelpers::SpawnActor(Fx.World, Name, nullptr, { TEXT("RS_Track") });
        }

        WS->DiscoverTaggedActors();
        TArray<FString> Got;
        for (const FTrackedActor& Tracked : WS->TrackedActors)
        {
            Got.Add(Tracked.Actor.IsValid() ? Tracked.Actor->GetName() : FString(TEXT("<gone>")));
        }
        TestEqual(FString::Printf(TEXT("spawn order %d: TrackedActors in name order (apple, Bee, cat)"), Run), FString::Join(Got, TEXT(",")), Expected);
        WS->TrackedActors.Empty();
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
