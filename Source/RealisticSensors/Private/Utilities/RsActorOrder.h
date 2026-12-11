// RsActorOrder.h — a world's actors in an order that does not depend on how the level was loaded.
//
// Identity that is handed out by walking the world (segmentation actor/instance ids,
// USemanticSegmentationSensor::AssignInstanceIDs; the TrackedActors order,
// USensorWorldSubsystem::DiscoverTaggedActors) walks it through FRsActorOrder::SortedActors, not a
// bare TActorIterator. A TActorIterator walks the level's load order, and in an editor world with
// external actors that is the sorted order of the external-actor FILE names, which hash the map's
// path: moving a map to a new path renumbered every id with no content change (a testbed finding).
// Ref: Engine/Source/Runtime/Engine/Private/ExternalPackageHelper.cpp:276-281 (UE 5.8,
// FExternalPackageHelper::GetSortedAssets, #if WITH_EDITOR): external actors load in file-name order.
//
// Private to the module; exported for the automation tests (RealisticSensors.ActorOrder.*).
#pragma once

#include "CoreMinimal.h"

class AActor;
class UWorld;

/** One actor's place in the stable order: its object name, then its level's map name. */
struct FRsActorOrderKey
{
    /** AActor::GetName(): the object name, which a map move keeps. Its CASE is not reliable outside
     *  the editor (FRsActorOrder::Less says why). */
    FString Name;
    /** FPackageName::GetShortName of the actor's LEVEL's package: the map file name. */
    FString Level;
};

class REALISTICSENSORS_API FRsActorOrder
{
public:
    /**
     * The stable order: Name, then Level, each ignoring case; then Name, then Level, each with case
     * (the tie-breaks: two keys that differ only in case still order the same way every time). Every
     * compare names its ESearchCase (FString's own `<` ignores case). Not FNameFastLess (FName index
     * order: whatever was loaded first), and not the actor label (editor-only).
     *
     * NOTE: the primary keys ignore case because a cooked/packaged build's FName is not
     * case-preserving (WITH_CASE_PRESERVING_NAME is WITH_EDITORONLY_DATA,
     * Engine/Source/Runtime/Core/Public/UObject/NameTypes.h:33, UE 5.8): GetName() there returns
     * whichever spelling of the name was registered first, so a case-sensitive primary key would
     * again depend on load order (owner 2026-10-29, amends that finding's case-sensitive key).
     *
     * @param A  a key
     * @param B  another key
     * @return   true when A sorts before B
     */
    static bool Less(const FRsActorOrderKey& A, const FRsActorOrderKey& B);

    /**
     * The key of one actor.
     *
     * @param Actor  an actor in a world
     * @return       its name and its level's short package name ("" when it has no level)
     */
    static FRsActorOrderKey KeyOf(const AActor& Actor);

    /**
     * The positions 0..Keys.Num()-1 sorted by Less. Equal keys keep their input order (a stable
     * sort: TArray::Sort is not stable).
     *
     * @param Keys  the keys, in input order
     * @return      the input positions, in the stable order
     */
    static TArray<int32> Order(const TArray<FRsActorOrderKey>& Keys);

    /**
     * Every actor TActorIterator<AActor> visits in World, in the stable order.
     *
     * @param World  the world to walk
     * @return       its actors, sorted by Less of KeyOf; empty with no world
     */
    static TArray<AActor*> SortedActors(UWorld* World);
};
