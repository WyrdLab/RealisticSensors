// RsActorOrder.cpp — a world's actors in a load-order-independent order (RsActorOrder.h).
#include "Utilities/RsActorOrder.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Misc/PackageName.h"

bool FRsActorOrder::Less(const FRsActorOrderKey& A, const FRsActorOrderKey& B)
{
    // Case-blind first (RsActorOrder.h, Less: a packaged build's FName spelling is load-order
    // dependent), then with case, so keys that differ only in case still order the same way.
    if (const int32 C = A.Name.Compare(B.Name, ESearchCase::IgnoreCase))
    {
        return C < 0;
    }
    if (const int32 C = A.Level.Compare(B.Level, ESearchCase::IgnoreCase))
    {
        return C < 0;
    }
    if (const int32 C = A.Name.Compare(B.Name, ESearchCase::CaseSensitive))
    {
        return C < 0;
    }
    return A.Level.Compare(B.Level, ESearchCase::CaseSensitive) < 0;
}

FRsActorOrderKey FRsActorOrder::KeyOf(const AActor& Actor)
{
    FRsActorOrderKey Key;
    Key.Name = Actor.GetName();
    // NOTE: the LEVEL's package, not the actor's own outermost. With external actors (one file per
    // actor, World Partition or "use external actors") the actor's outermost is its external-actor
    // package, whose name hashes the map's path: exactly the path-dependent order this sort removes.
    // The level's package is the map, whose short name a move keeps. GetName() is unique only within
    // one level; streaming or World Partition levels can repeat a name, and the level separates most
    // of those. A tie can remain (two sublevels with one file name in different folders, a UEDPIE_N_
    // prefix on one side only): it is rare, and keeps the input (load) order, which StableSort keeps.
    if (const ULevel* Level = Actor.GetLevel())
    {
        Key.Level = FPackageName::GetShortName(Level->GetOutermost()->GetName());
    }
    return Key;
}

TArray<int32> FRsActorOrder::Order(const TArray<FRsActorOrderKey>& Keys)
{
    TArray<int32> Positions;
    Positions.Reserve(Keys.Num());
    for (int32 Index = 0; Index < Keys.Num(); ++Index)
    {
        Positions.Add(Index);
    }
    Positions.StableSort([&Keys](int32 A, int32 B) { return Less(Keys[A], Keys[B]); });
    return Positions;
}

TArray<AActor*> FRsActorOrder::SortedActors(UWorld* World)
{
    TArray<AActor*> Walked;
    TArray<FRsActorOrderKey> Keys;
    if (!World)
    {
        return Walked;
    }
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        Walked.Add(*It);
        Keys.Add(KeyOf(**It));
    }

    TArray<AActor*> Sorted;
    Sorted.Reserve(Walked.Num());
    for (const int32 Position : Order(Keys))
    {
        Sorted.Add(Walked[Position]);
    }
    return Sorted;
}
