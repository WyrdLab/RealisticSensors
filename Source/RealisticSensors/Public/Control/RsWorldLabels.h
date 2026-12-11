// RsWorldLabels.h — the types of a world's labels (RS ADR-0051): one data asset and one tag prefix per world, held by
// USensorWorldSubsystem (Private/Control/SensorWorldLabels.cpp).

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtrTemplates.h"

class AActor;
class UMeshComponent;

namespace RS::Labels
{
    /** The data asset a world labels with unless a project, a launch or SetLabelDefinition says otherwise: the CARLA
     *  palette shipped in the plugin's content (the asset every sensor's constructor loaded before ADR-0051). */
    inline const TCHAR* const DefaultPalettePath =
        TEXT("/RealisticSensors/SensorPresets/CameraSensors/Segmentation/DA_SEG_CARLA.DA_SEG_CARLA");

    /** The label tag prefix a world reads unless it is given another: `RS_Seg=` (tag "RS_Seg=Car" or "RS_Seg=14"). */
    inline const TCHAR* const DefaultTagPrefix = TEXT("RS_Seg=");

    /** A tag prefix's key, the way FSensorExportUtils::ParseRsTag matches it: trimmed, with one trailing '=' or ':'
     *  stripped. Two prefixes name the same key when their keys are equal ignoring case.
     *  @param Prefix  A tag prefix as configured ("RS_Seg=", "RS_Seg", " rs_seg: ").
     *  @return The bare key ("RS_Seg"); empty for an empty or separator-only prefix. */
    inline FString TagPrefixKey(const FString& Prefix)
    {
        FString Key = Prefix.TrimStartAndEnd();
        if (Key.EndsWith(TEXT("="), ESearchCase::CaseSensitive) || Key.EndsWith(TEXT(":"), ESearchCase::CaseSensitive))
        {
            Key = Key.LeftChop(1);
        }
        return Key;
    }

    /** The highest instance number a world hands out (RS ADR-0052): 16 bits less the top 256 numbers, whose high byte
     *  (ClassOnlyHighByte) means "the low byte is a class; no instance". */
    inline constexpr uint32 MaxInstanceNumber = 65279;

    /** The high byte of a number that names no instance: its low byte is a class. A labelled mesh past
     *  MaxInstanceNumber wears it during a loan, so it keeps its class in every picture (RS ADR-0052). */
    inline constexpr uint8 ClassOnlyHighByte = 255;
}

/** Which byte of a 16-bit instance number a loan writes into the stencils (USensorWorldSubsystem::LendInstanceStencils;
 *  RS ADR-0052). */
enum class ERsInstanceByte : uint8
{
    /** The number's low byte (number % 256). */
    Low,
    /** The number's high byte (number / 256). */
    High,
};

/** The world's instance tables (RS ADR-0052): what a capture with instances needs to read its pictures. Built from the
 *  world's records the first time they are asked for after the label generation moved, never per frame, in a block
 *  never written again (USensorWorldSubsystem::GetInstanceTables): a frame keeps its pointer and decodes with it. */
struct FRsInstanceTables
{
    /** The class each instance number shows in the class picture: the ClassID of the mesh that holds it (its actor's
     *  class under an actor tag). Indexed by number; 0 for a number no live mesh holds, and at index 0. */
    TArray<uint8> ClassOfInstance;
    /** The draws a capture with instances makes: 2 when bStartInstancesInTwoDraws was set when the numbering began, when
     *  a number above 255 has been handed out since it began, or when a labelled mesh has no number (it wears the
     *  class-only pair, which reads only with two draws); else 1. While an instance reader lives it goes back to 1 only
     *  at a quiet session start, which numbers the world again from 1 with no reader's frame in flight
     *  (USensorWorldSubsystem::InstanceDraws, NumberInstancesAgainAtSessionStart). */
    int32 Draws = 1;
};

/** What a sensor reads labels for (USensorWorldSubsystem::AddLabelReader). A segmentation sensor is ClassOnly or
 *  Instances; both read the class at rest from each mesh's stencil through the world's tables (a mesh on thermal's
 *  private number included), and an instance reader is lent the numbers inside its own capture (RS ADR-0052). */
enum class ERsLabelReaderUse : uint8
{
    /** A segmentation sensor with instance output off. */
    ClassOnly,
    /** A segmentation sensor with instance output on (instances by stencil draws). */
    Instances,
    /** A LiDAR with semantic labels on. */
    Lidar,
    /** A thermal sensor in stencil mode. */
    Thermal,
};

/** The world's record of one mesh it touched (RS ADR-0051): what it labelled the mesh with, and the mesh's own values,
 *  read once at the first touch, which the last reader's leave puts back. */
struct FRsMeshLabel
{
    TWeakObjectPtr<UMeshComponent> Mesh;
    TWeakObjectPtr<AActor> Owner;
    /** The mesh's own stencil and custom depth switch before the world touched it. */
    int32 OriginalStencil = 0;
    bool bOriginalRenderCustomDepth = false;
    /** A tag gives the mesh a class now (ClassID; a tag of class 0 is one too, and labels nothing). */
    bool bTagged = false;
    /** The class: its actor's tag's when the actor is tagged, else its own tag's. What it shows in every picture. */
    uint8 ClassID = 0;
    /** The part's class (RS ADR-0052): its own tag's, read under an actor tag too; its actor's when it has none, or one
     *  that names no class. Equal to ClassID without an actor tag. */
    uint8 PartClassID = 0;
    /** Its actor carries a label tag (RS ADR-0052): OwnerClassID is that tag's class. */
    bool bOwnerTagged = false;
    /** The class of its actor's label tag; 0 when bOwnerTagged is false. */
    uint8 OwnerClassID = 0;
    /** A stencil typed by hand with no tag: the world switched its custom depth off (decision 3). */
    bool bSwitchedOff = false;
    /** The instance number the world gave the mesh; 0 = none. */
    uint32 InstanceID = 0;
    /** Thermal's private number for the mesh (a per-actor thermal override), handed out by the world; 0 = none. */
    uint8 PrivateStencil = 0;
    /** The thermal sensors that asked for that number; it goes when the last of them releases it. */
    TArray<TWeakObjectPtr<const UObject>> PrivateHolders;
};

/** The world's tables (RS ADR-0051): what each stencil value a mesh can show at rest stands for, built from the world's
 *  records when a label or a private number changes, never per frame (USensorWorldSubsystem::GetLabelTables). A
 *  segmentation frame copies them at its capture (FSegFrameTables). No instance number rests in a stencil (RS
 *  ADR-0052): the only values the world hands out are thermal's private numbers. */
struct FRsLabelTables
{
    /** The class each stencil value denotes: a value the world did not hand out is itself (a class number, or 0 for
     *  unlabelled); thermal's private number is its mesh's class (0 for a mesh no tag labels). */
    uint8 ClassOfStencil[256] = {};
    /** The actor a private number's mesh belongs to; null for a value the world did not hand out. What a thermal
     *  override held by actor follows. */
    FObjectKey OwnerOfStencil[256];
};

/** The world's record of an actor whose meshes it numbered as instances (RS ADR-0051), kept until the actor is
 *  destroyed, the last instance reader leaves, or the world numbers again from 1 (RenumberInstances: rescan_world, a
 *  sensor's own rescan when it reads the numbers alone, a quiet session start), which makes every record afresh. */
struct FRsActorLabel
{
    TWeakObjectPtr<AActor> Actor;
    /** Its labelled meshes carry their instance numbers now (false after an untag, until a retag). */
    bool bNumbered = false;
    /** The actor id every segmentation sensor exports for it (instance_map.json `actor_id`), handed out at the first
     *  registration that asks (USensorWorldSubsystem::ActorIDOf); 0 = none yet. */
    uint32 ActorID = 0;

    /** A number's key (RS ADR-0052): the mesh's component name, class, part class and owner (its actor tag's class;
     *  -1 when the actor carries none). */
    using FGivenKey = TTuple<FName, uint8, uint8, int16>;

    /** Every number its meshes were given since the world's numbering began, by its key. A mesh wears the
     *  number of its key as it is now: the number first given to that key (a retag after an untag, or a tag edited
     *  back), else the next. So any change of the key (a class, a part tag edited under an actor tag, an actor tag
     *  added or removed) takes another number, and a record never changes what it says (RS ADR-0052). Keyed by
     *  FName, which compares ignoring case as segmentation's records always did, and is looked up without making a
     *  string. */
    TMap<FGivenKey, uint32> GivenIDs;

    /** The key of a mesh's number now.
     *  @param ComponentName  The mesh's component name (GetFName).
     *  @param Rec            The world's record of the mesh.
     *  @return Its key. */
    static FGivenKey KeyOf(FName ComponentName, const FRsMeshLabel& Rec)
    {
        return MakeTuple(ComponentName, Rec.ClassID, Rec.PartClassID,
            static_cast<int16>(Rec.bOwnerTagged ? Rec.OwnerClassID : -1));
    }

    /** The number given to a key.
     *  @param Key  The key (KeyOf).
     *  @return The number; 0 when none was given. */
    uint32 FindGivenID(const FGivenKey& Key) const
    {
        return GivenIDs.FindRef(Key);
    }
};
