// USensorWorldSubsystem's tracked actors and components: finding and registering them, and
// ExportActorMetadata, which writes their poses, the context block `properties.rs.context` (the
// declared values, RS ADR-0047), the environment block `properties.rs.environment` (the world's
// runtime environment state, RS ADR-0048 decision 11) and the property trackers' values when actor
// metadata export is on.

#include "Control/SensorWorldSubsystem.h"
#include "Components/MeshComponent.h"
#include "Core/RsJson.h"   // RS::Json::Serialize — every RS JSON writer goes through it
#include "Control/PropertyTrackerActor.h"
#include "Control/ThermalEnvFormat.h"   // StateToJson — get_environment {}'s writer
#include "Control/ThermalWorldSubsystem.h"
#include "Control/WeatherEnvironmentVolume.h"
#include "Core/SensorExportUtils.h"
#include "Core/RsNameRegistry.h"
#include "Engine/World.h"
#include "Core/SensorOutput.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Serialization/JsonSerializer.h"
#include "Core/LogCategories.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes
#include "Utilities/RsActorOrder.h"

// ============================================================================
// Actor Tracking
// ============================================================================

bool USensorWorldSubsystem::IsTrackTagged(const AActor* Actor)
{
    return Actor && Actor->Tags.ContainsByPredicate([](const FName& Tag) {
        return Tag.ToString().Equals(TEXT("RS_Track"), ESearchCase::IgnoreCase);
    });
}

namespace
{

    TSharedPtr<FJsonValue> TrackedValueToJson(const FTrackedValue& Value)
    {
        switch (Value.Type)
        {
            case FTrackedValue::EType::Float:
                return MakeShared<FJsonValueNumber>(Value.NumericValue);
            case FTrackedValue::EType::Int:
                return MakeShared<FJsonValueNumber>(static_cast<int64>(Value.NumericValue));
            case FTrackedValue::EType::Bool:
                return MakeShared<FJsonValueBoolean>(Value.BoolValue);
            case FTrackedValue::EType::String:
            default:
                return MakeShared<FJsonValueString>(Value.StringValue);
            case FTrackedValue::EType::Json:
            {
                TSharedPtr<FJsonObject> Parsed;
                TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Value.StringValue);
                if (FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid())
                {
                    return MakeShared<FJsonValueObject>(Parsed);
                }
                // Fall back to string if parse fails
                return MakeShared<FJsonValueString>(Value.StringValue);
            }
        }
    }

    void SetNestedJsonValue(TSharedPtr<FJsonObject> Root, const FString& DottedKey, TSharedPtr<FJsonValue> Value)
    {
        TArray<FString> Parts;
        DottedKey.ParseIntoArray(Parts, TEXT("."), true);

        if (Parts.Num() == 0)
        {
            return;
        }

        // Navigate/create nested objects for all but the last part
        TSharedPtr<FJsonObject> Current = Root;
        for (int32 i = 0; i < Parts.Num() - 1; ++i)
        {
            const FString& Part = Parts[i];
            
            if (!Current->HasField(Part))
            {
                Current->SetObjectField(Part, MakeShared<FJsonObject>());
            }
            
            const TSharedPtr<FJsonObject>* Nested = nullptr;
            if (Current->TryGetObjectField(Part, Nested) && Nested)
            {
                Current = *Nested;
            }
            else
            {
                // Field exists but isn't an object - overwrite with object
                TSharedPtr<FJsonObject> NewObj = MakeShared<FJsonObject>();
                Current->SetObjectField(Part, NewObj);
                Current = NewObj;
            }
        }

        // Set the value at the leaf
        Current->SetField(Parts.Last(), Value);
    }
}

void USensorWorldSubsystem::DiscoverTaggedActors()
{
    TrackedActors.Empty();

    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    // Name order, not load order: TrackedActors' order must not move when a map moves
    // (Utilities/RsActorOrder.h).
    for (AActor* Actor : FRsActorOrder::SortedActors(World))
    {
        if (!IsTrackTagged(Actor))
        {
            continue;
        }

        FTrackedActor Tracked;
        Tracked.Actor = Actor;
        Tracked.Flags = EActorTrackFlags::All;
        Tracked.bHasPreviousTransform = false;

        TrackedActors.Add(Tracked);
        // Its name is TrackedActors' `name` from the first frame on. The session commits to writing
        // it here: recorded from take-in.
        FRsNameRegistry::NameForWriting(Actor, FRsNameRegistry::WriteBy(ERsNameWriter::TrackedActor, Driver, *this));

        UE_LOG(LogRealisticSensors, Log,
            TEXT("SensorWorldSubsystem: Tracking actor '%s' (flags: 0x%02X)"),
            *Actor->GetName(), static_cast<uint8>(Tracked.Flags));
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("SensorWorldSubsystem: Discovered %d tagged actors for tracking"),
        TrackedActors.Num());
}

void USensorWorldSubsystem::RegisterTrackedActor(AActor* Actor)
{
    if (!Actor || !Driver.IsSessionActive())
    {
        return;
    }

    // Check if already tracked
    for (const FTrackedActor& Existing : TrackedActors)
    {
        if (Existing.Actor.Get() == Actor)
        {
            return;
        }
    }

    // Actor must have RS_Track tag
    if (!IsTrackTagged(Actor))
    {
        return;
    }

    FTrackedActor Tracked;
    Tracked.Actor = Actor;
    Tracked.Flags = EActorTrackFlags::All;
    Tracked.bHasPreviousTransform = false;

    TrackedActors.Add(Tracked);
    // A late arrival is recorded from take-in like one found at session start — and like it only
    // while TrackedActors is exported (StartRecording's gate on DiscoverTaggedActors): with it off,
    // the actor's name reaches no output here. Never for an actor already being destroyed: taken in
    // during its Destroy() (IsValid holds through its EndPlay), it is garbage before the next export
    // reads TrackedActors, so its name would be recorded and never written. Its first
    // write is where the arrival Warning judges it (HandleNewNameEntry): one tick after its spawn.
    // Tests: RealisticSensors.ActorNames.LateArrival.UnnamedSpawnedActorWarnsOnce.
    if (bExportActorMetadata)
    {
        if (IsValid(Actor) && !Actor->IsActorBeingDestroyed())
        {
            FRsNameRegistry::NameForWriting(Actor, FRsNameRegistry::WriteBy(ERsNameWriter::TrackedActor, Driver, *this));
        }
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("SensorWorldSubsystem: Registered tracked actor '%s' mid-recording (total: %d)"),
        *Actor->GetName(), TrackedActors.Num());
}

// ============================================================================
// Tracked Components
// ============================================================================

void USensorWorldSubsystem::RegisterTrackedComponent(AActor* Owner, USceneComponent* Component,
                                                     uint32 InstanceID)
{
    TrackComponent(Owner, Component, InstanceID, /*bForNumber*/ false);
}

void USensorWorldSubsystem::TrackComponent(AActor* Owner, USceneComponent* Component, uint32 Id, bool bForNumber)
{
    if (!Owner || !Component)
    {
        return;
    }

    FTrackedComponentSet& Set = TrackedComponents.FindOrAdd(Owner);
    FTrackedComponent* Tracked = Set.Components.FindByPredicate(
        [Component](const FTrackedComponent& C) { return C.Component.Get() == Component; });
    if (!Tracked)
    {
        Tracked = &Set.Components.AddDefaulted_GetRef();
        Tracked->Component = Component;
    }
    // A re-registration (e.g. a rescan) adopts the new ID. What TrackedActors wrote is kept by component
    // (FTrackedActor::WrittenParts), not here: under the id it was last written with, a component that has not moved
    // is not written again; under another id it is listed in the next frame's `removed` under the old id and written
    // again under the new one in that frame, moved or not (ExportActorMetadata).
    // A host's registration and the numbering's share the entry (RS ADR-0052 decision 14): the number shows while the
    // mesh carries one, the host's id otherwise.
    // Tests: RealisticSensors.Labels.Numbers.TrackedComponentsAHostRegisteredAreKept,
    // RealisticSensors.TrackedActors.Removed.RenumberedPartIsListedAndWrittenAgain.
    if (bForNumber)
    {
        // Why a change of number happened is the numbering's to note (NumberActorInstances): it is seen at the frame,
        // as an id other than the one written.
        Tracked->bForNumber = true;
        Tracked->InstanceID = Id;
    }
    else
    {
        Tracked->bByHost = true;
        Tracked->HostInstanceID = Id;
        Tracked->InstanceID = Tracked->bForNumber ? Tracked->InstanceID : Id;
    }
}

bool USensorWorldSubsystem::GiveBackNumber(FTrackedComponent& Tracked)
{
    if (!Tracked.bForNumber)
    {
        return false;
    }
    Tracked.bForNumber = false;
    Tracked.InstanceID = Tracked.HostInstanceID;
    return !Tracked.bByHost;
}

void USensorWorldSubsystem::NotePartLeaving(const USceneComponent* Component, ERsPartLeft Why)
{
    // Only the world recorder's TrackedActors lists a part that left, and only its next frame reads the note: nothing is
    // kept while it does not record them, so nothing piles up (the frame build, StartRecording and StopRecording clear
    // the rest).
    if (Component && IsRecording() && bExportActorMetadata)
    {
        PartLeaveReasons.Add(FObjectKey(Component), Why);
    }
}

void USensorWorldSubsystem::UnregisterTrackedComponents(AActor* Owner)
{
    if (!Owner)
    {
        return;
    }
    if (const FTrackedComponentSet* Set = TrackedComponents.Find(Owner))
    {
        for (const FTrackedComponent& Tracked : Set->Components)
        {
            NotePartLeaving(Tracked.Component.Get(), ERsPartLeft::Unregistered);
        }
    }
    TrackedComponents.Remove(Owner);
}

void USensorWorldSubsystem::UnregisterNumberedComponents(AActor& Actor, bool bLabelLost)
{
    FTrackedComponentSet* Set = TrackedComponents.Find(&Actor);
    if (!Set)
    {
        return;
    }
    for (int32 i = Set->Components.Num() - 1; i >= 0; --i)
    {
        FTrackedComponent& Tracked = Set->Components[i];
        if (Tracked.bForNumber)
        {
            // Its number goes: the entry goes, or goes back to the host's id. Either way the number written leaves the
            // recording, unless the numbering gives it the same number again before the next frame (NumberActorInstances
            // then notes why its number changed, if it did).
            const USceneComponent* Component = Tracked.Component.Get();
            NotePartLeaving(Component, bLabelLost
                ? LabelLostReason(Actor, Cast<UMeshComponent>(Component))
                : ERsPartLeft::Renumbered);
        }
        if (GiveBackNumber(Tracked))
        {
            Set->Components.RemoveAt(i);
        }
    }
    if (Set->Components.Num() == 0)
    {
        TrackedComponents.Remove(&Actor);
    }
}

void USensorWorldSubsystem::UnregisterUnlabelledNumberedComponents(AActor& Actor, const TArray<UMeshComponent*>& Labelled)
{
    FTrackedComponentSet* Set = TrackedComponents.Find(&Actor);
    if (!Set)
    {
        return;
    }
    for (int32 i = Set->Components.Num() - 1; i >= 0; --i)
    {
        FTrackedComponent& Tracked = Set->Components[i];
        UMeshComponent* Mesh = Cast<UMeshComponent>(Tracked.Component.Get());
        if (!Tracked.bForNumber || !Mesh || Labelled.Contains(Mesh))
        {
            continue;
        }
        NotePartLeaving(Mesh, LabelLostReason(Actor, Mesh));
        if (GiveBackNumber(Tracked))
        {
            Set->Components.RemoveAt(i);
        }
    }
    if (Set->Components.Num() == 0)
    {
        TrackedComponents.Remove(&Actor);
    }
}

void USensorWorldSubsystem::SweepNumberedComponents()
{
    check(IsInGameThread());
    // The numbering stopped (StopNumbering): every registration it made goes, a host's goes back to the host's id
    // (RS ADR-0052 decision 14's sweep, made at once: inside the world recorder's recording too, whose next TrackedActors
    // frame lists each written one as "unnumbered").
    for (auto It = TrackedComponents.CreateIterator(); It; ++It)
    {
        TArray<FTrackedComponent>& Components = It.Value().Components;
        for (int32 i = Components.Num() - 1; i >= 0; --i)
        {
            FTrackedComponent& Tracked = Components[i];
            if (Tracked.bForNumber)
            {
                NotePartLeaving(Tracked.Component.Get(), ERsPartLeft::Unnumbered);
            }
            if (GiveBackNumber(Tracked))
            {
                Components.RemoveAt(i);
            }
        }
        if (Components.Num() == 0)
        {
            It.RemoveCurrent();
        }
    }
}

bool USensorWorldSubsystem::GetTrackedFrameRange(const FString& ActorName,
                                                 int64& OutFirstFrame, int64& OutLastFrame) const
{
    const FActorFrameRange* Range = TrackedFrameRanges.Find(ActorName);
    if (!Range || Range->FirstFrame < 0)
    {
        return false;
    }
    OutFirstFrame = Range->FirstFrame;
    OutLastFrame = Range->LastFrame;
    return true;
}

bool USensorWorldSubsystem::HasComponentPoseChanged(const FTransform& Previous,
                                                    const FTransform& Current) const
{
    // Compared per channel rather than as one transform distance: the three channels
    // carry different units, and a rotation-only articulation (a fork tilting in place)
    // must register as movement even though its location is unchanged.
    if (!Current.GetLocation().Equals(Previous.GetLocation(), ComponentPoseEpsilonCm))
    {
        return true;
    }

    const FRotator Delta = (Current.Rotator() - Previous.Rotator()).GetNormalized();
    if (FMath::Abs(Delta.Pitch) > ComponentPoseEpsilonDeg
        || FMath::Abs(Delta.Yaw) > ComponentPoseEpsilonDeg
        || FMath::Abs(Delta.Roll) > ComponentPoseEpsilonDeg)
    {
        return true;
    }

    return !Current.GetScale3D().Equals(Previous.GetScale3D(), ComponentPoseEpsilonScale);
}

// `removed`: who left (RS ADR-0054). Every TrackedActors frame carries it, after `actors` and before `properties`,
// with both lists always there (empty when nobody left):
//   "removed": { "actors":     [ {"name": "...", "reason": "..."} ],
//                "components": [ {"actor": "...", "instance_id": 41, "reason": "..."} ] }
// An entry means: from this frame on, that actor, or that part (an actor's tracked component), is not in the recording;
// its last record is the one before this frame. It is written in the first frame built after the world recorder stopped
// tracking it, and only for what this recording's stream HAS written: an actor under the name its records were written
// under (FTrackedActor::WrittenName), a part under that name and the instance_id its last record carried
// (FTrackedActor::WrittenParts). An actor that leaves takes its parts with it: only the actor is listed. Something that
// comes back is written again in full in its first frame back, as a first appearance is (its written history went with
// its entry). A reader reads a frame's removals FIRST, then its records: a part listed under 41 and a record for 41 in
// one frame means the old holder of 41 left and a new one is here.
// Sorted so that two runs give the same bytes: actors by name, components by actor name, then instance_id, then reason;
// names by FRsActorOrder::Less (ignoring case, then with case), the rule the plugin orders actor names by.
//
// The one list of reasons (the code path that ends the tracking -> `reason`):
//  actors (`removed.actors`; the actor's parts go with it, none of them is listed):
//   its weak pointer is no longer valid at a frame's build (destroyed; see the NOTE below)  -> "destroyed"
//   the name it is written under now differs, with case, from the one its records were written under (an RS_Name tag
//     edited): the OLD name is listed and the actor is written in full under the new one in the same frame, its parts
//     too (a first appearance under the new name)                                          -> "renamed"
//  parts (`removed.components`, under the id the part's last record carried):
//   its component is destroyed (it no longer resolves at the frame's build), whatever note it has -> "destroyed"
//   its label went: NumberActorInstances finds no labelled mesh on the actor (UnregisterNumberedComponents, bLabelLost),
//     or this mesh lost its own label while a sibling keeps one (UnregisterUnlabelledNumberedComponents), or a relabel
//     of the actor leaves this mesh without one; LabelLostReason: no label tag key left    -> "untagged",
//     a key left that resolves to no class                                                -> "unlabeled"
//   its label changed: a relabel (RelabelActor, RelabelWorld; NumberActorInstances with Reclassified) gives the mesh
//     another number, its label's key being another                                        -> "reclassified"
//   the world renumbers (RenumberInstances: rescan_world, a lone sensor's own rescan, the first instance reader, a
//     quiet session start) and the mesh's number changes                                   -> "renumbered"
//   a host's id replaced by a world number (the written id is the part's HostInstanceID and it is numbered now) -> "renumbered"
//   a host registering its part again under another id                                     -> "renumbered"
//   a labelled part left without a number: the numbering stopped (StopNumbering's sweep, at once, inside a recording
//     too), or the world is past its number limit (NumberActorInstances); its label stands -> "unnumbered"
//   a host takes its registration back (UnregisterTrackedComponents)                       -> "unregistered"
//   (a part no longer tracked, alive, with no note: no path does that today; it is written as "unregistered")
//  A changed id is listed under the OLD id and the part is written again under the new one in the same frame, moved or
//  not: so is a number going back to the host's id (GiveBackNumber on a part a host registered too), with the reason of
//  what took the number ("untagged" / "unlabeled" / "unnumbered").
//  The reason is the LAST cause noted for the part before the frame is built: a rescan_world that finds a label change
//  numbers the world again after the relabel, so that part reads "renumbered"; and any later NumberActorInstances on the
//  actor notes each of its labelled meshes again (a rescan, then a sibling's retag before the frame: "reclassified" for
//  a part that was only renumbered).
// "destroyed", "untagged", "unlabeled" and "reclassified" are the instance map's words for the same events (an actor
// period's end_reason, SemanticSegmentationInstances.cpp); "renamed", "renumbered", "unnumbered" and "unregistered" are
// this file's, the map has none.
// NOTE: what leaves after a recording's LAST frame is never written (no frame follows). For actors, a segmentation
// sensor's instance map covers it: its periods end at the stop. A new recording starts with nothing pending and no memory
// of the last one: its FTrackedActors are built anew (DiscoverTaggedActors) and PartLeaveReasons is cleared at every
// start and stop. Removals noticed between two captures wait for the next frame built; with TrackedActors off
// (bExportActorMetadata) nothing is noted (NotePartLeaving) and nothing is written.
// NOTE: an actor whose LEVEL is streamed out is not destroyed by a call: it stays valid, and written, until it is marked
// as garbage. In a game world, with LevelStreaming.ShouldReuseUnloadedButStillAroundLevels at its default 1, that
// happens only when the next garbage collection begins (FLevelStreamingGCHelper::RequestUnload keeps the level pending;
// OnPreGarbageCollect -> PrepareStreamedOutLevelForGC marks its objects as garbage), so its "destroyed" entry lands in
// a frame the garbage collection chooses; with the variable 0, at the unload or the end of that world tick.
// Ref: UE 5.8 Engine/Source/Runtime/Engine/Private/LevelStreamingGCHelper.cpp:47-96, :119-127, :152-204;
// LevelStreaming.cpp:96, :173-187.
// Tests: RealisticSensors.TrackedActors.Removed.*.
namespace
{
    const TCHAR* PartLeftWord(ERsPartLeft Why)
    {
        switch (Why)
        {
            case ERsPartLeft::Untagged:     return TEXT("untagged");
            case ERsPartLeft::Unlabeled:    return TEXT("unlabeled");
            case ERsPartLeft::Reclassified: return TEXT("reclassified");
            case ERsPartLeft::Renumbered:   return TEXT("renumbered");
            case ERsPartLeft::Unnumbered:   return TEXT("unnumbered");
            case ERsPartLeft::Unregistered: return TEXT("unregistered");
        }
        return TEXT("unregistered");
    }
    const TCHAR* const DestroyedWord = TEXT("destroyed");
    const TCHAR* const RenamedWord = TEXT("renamed");

    struct FRemovedActor
    {
        FString Name;
        const TCHAR* Reason = nullptr;
    };

    struct FRemovedPart
    {
        FString Actor;
        uint32 InstanceID = 0;
        const TCHAR* Reason = nullptr;
    };

    bool NameLess(const FString& A, const FString& B)
    {
        return FRsActorOrder::Less(FRsActorOrderKey{ A, FString() }, FRsActorOrderKey{ B, FString() });
    }

    /** The `removed` object, its lists sorted (the rule above). */
    TSharedRef<FJsonObject> RemovedToJson(TArray<FRemovedActor>& Actors, TArray<FRemovedPart>& Parts)
    {
        Actors.Sort([](const FRemovedActor& A, const FRemovedActor& B)
        {
            if (NameLess(A.Name, B.Name)) { return true; }
            if (NameLess(B.Name, A.Name)) { return false; }
            return FCString::Strcmp(A.Reason, B.Reason) < 0;
        });
        Parts.Sort([](const FRemovedPart& A, const FRemovedPart& B)
        {
            if (NameLess(A.Actor, B.Actor)) { return true; }
            if (NameLess(B.Actor, A.Actor)) { return false; }
            if (A.InstanceID != B.InstanceID) { return A.InstanceID < B.InstanceID; }
            return FCString::Strcmp(A.Reason, B.Reason) < 0;
        });

        TArray<TSharedPtr<FJsonValue>> ActorsArray;
        for (const FRemovedActor& Removed : Actors)
        {
            TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
            Entry->SetStringField(TEXT("name"), Removed.Name);
            Entry->SetStringField(TEXT("reason"), Removed.Reason);
            ActorsArray.Add(MakeShared<FJsonValueObject>(Entry));
        }
        TArray<TSharedPtr<FJsonValue>> PartsArray;
        for (const FRemovedPart& Removed : Parts)
        {
            TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
            Entry->SetStringField(TEXT("actor"), Removed.Actor);
            // As a part's record writes it (the components loop below).
            Entry->SetNumberField(TEXT("instance_id"), static_cast<double>(Removed.InstanceID));
            Entry->SetStringField(TEXT("reason"), Removed.Reason);
            PartsArray.Add(MakeShared<FJsonValueObject>(Entry));
        }
        // NOTE: keys go out in the order they are added (the NOTE at `properties` below).
        TSharedRef<FJsonObject> Removed = MakeShared<FJsonObject>();
        Removed->SetArrayField(TEXT("actors"), ActorsArray);
        Removed->SetArrayField(TEXT("components"), PartsArray);
        return Removed;
    }
}

void USensorWorldSubsystem::ExportActorMetadata(const FSensorTimingInfo& TimingInfo)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_World_TrackedActors);
    // Build root JSON object
    TSharedPtr<FJsonObject> RootObject = MakeShared<FJsonObject>();
    // The same two time fields as every sensor frame (ADR-0034), exact integers. The pose is
    // read now, at the capture instant: start == end.
    RootObject->SetField(TEXT("frame"), FSensorMetadataBuilder::ExactInteger(TimingInfo.FrameNumber));
    RootObject->SetField(TEXT("capture_start_ns"), FSensorMetadataBuilder::ExactInteger(TimingInfo.CaptureStartNs));
    RootObject->SetField(TEXT("capture_end_ns"), FSensorMetadataBuilder::ExactInteger(TimingInfo.CaptureEndNs));

    // Build actors array
    TArray<TSharedPtr<FJsonValue>> ActorsArray;
    const FRsNameWrite TrackedWrite = FRsNameRegistry::WriteBy(ERsNameWriter::TrackedActor, Driver, *this);
    // `removed` (the comment above this function).
    TArray<FRemovedActor> RemovedActors;
    TArray<FRemovedPart> RemovedParts;

    for (int32 i = TrackedActors.Num() - 1; i >= 0; --i)
    {
        FTrackedActor& Tracked = TrackedActors[i];

        // Remove invalid actors: one the stream wrote is listed, alone (its parts go with it).
        if (!Tracked.Actor.IsValid())
        {
            if (Tracked.bHasPreviousSerialized)
            {
                RemovedActors.Add({ Tracked.WrittenName, DestroyedWord });
            }
            TrackedActors.RemoveAtSwap(i);
            continue;
        }

        AActor* Actor = Tracked.Actor.Get();
        FTransform CurrentTransform = Actor->GetActorTransform();

        TSharedPtr<FJsonObject> ActorObject = MakeShared<FJsonObject>();
        
        // Shared with every other exporter — this string is the cross-file join key.
        const FString ActorName = FRsNameRegistry::NameForWriting(Actor, TrackedWrite);

        // Renamed since its last record (the name is read each frame): the old name leaves, with its parts, and the
        // actor is written in full under the new one, its parts too (each a first appearance under the new name).
        // Compared with case: a reader keys on the name as written.
        // Test: RealisticSensors.TrackedActors.Removed.RenamedActorLeavesUnderItsOldName.
        if (Tracked.bHasPreviousSerialized && !ActorName.Equals(Tracked.WrittenName, ESearchCase::CaseSensitive))
        {
            RemovedActors.Add({ Tracked.WrittenName, RenamedWord });
            Tracked.bHasPreviousSerialized = false;
            Tracked.PreviousSerialized.Reset();
            Tracked.WrittenParts.Reset();
        }

        ActorObject->SetStringField(TEXT("name"), ActorName);

        ActorObject->SetStringField(TEXT("class"), Actor->GetClass()->GetName());

        // Stamp the observed frame span. Keyed by exported name so it outlives the actor —
        // a consumer asking "was this legitimately gone by frame N" needs the answer most
        // for actors that no longer exist.
        {
            FActorFrameRange& Range = TrackedFrameRanges.FindOrAdd(ActorName);
            if (Range.FirstFrame < 0)
            {
                Range.FirstFrame = TimingInfo.FrameNumber;
            }
            Range.LastFrame = TimingInfo.FrameNumber;
        }

        // Transform (always exported)
        {
            TSharedPtr<FJsonObject> TransformObject = MakeShared<FJsonObject>();

            FVector Position = CurrentTransform.GetLocation();
            TArray<TSharedPtr<FJsonValue>> PosArray;
            PosArray.Add(MakeShared<FJsonValueNumber>(Position.X));
            PosArray.Add(MakeShared<FJsonValueNumber>(Position.Y));
            PosArray.Add(MakeShared<FJsonValueNumber>(Position.Z));
            TransformObject->SetArrayField(TEXT("position"), PosArray);

            FRotator Rotation = CurrentTransform.Rotator();
            TArray<TSharedPtr<FJsonValue>> RotArray;
            RotArray.Add(MakeShared<FJsonValueNumber>(Rotation.Pitch));
            RotArray.Add(MakeShared<FJsonValueNumber>(Rotation.Yaw));
            RotArray.Add(MakeShared<FJsonValueNumber>(Rotation.Roll));
            TransformObject->SetArrayField(TEXT("rotation_pyr"), RotArray);

            FVector Scale = CurrentTransform.GetScale3D();
            TArray<TSharedPtr<FJsonValue>> ScaleArray;
            ScaleArray.Add(MakeShared<FJsonValueNumber>(Scale.X));
            ScaleArray.Add(MakeShared<FJsonValueNumber>(Scale.Y));
            ScaleArray.Add(MakeShared<FJsonValueNumber>(Scale.Z));
            TransformObject->SetArrayField(TEXT("scale"), ScaleArray);

            ActorObject->SetObjectField(TEXT("transform"), TransformObject);
        }

        // Forward vector (cheap — derived from transform)
        if (EnumHasAnyFlags(Tracked.Flags, EActorTrackFlags::ForwardVector))
        {
            FVector Forward = Actor->GetActorForwardVector();
            TArray<TSharedPtr<FJsonValue>> ForwardArray;
            ForwardArray.Add(MakeShared<FJsonValueNumber>(Forward.X));
            ForwardArray.Add(MakeShared<FJsonValueNumber>(Forward.Y));
            ForwardArray.Add(MakeShared<FJsonValueNumber>(Forward.Z));
            ActorObject->SetArrayField(TEXT("forward_vector"), ForwardArray);
        }

        // Bounding box (re-queried per frame for skeletal meshes / moving sub-components)
        if (EnumHasAnyFlags(Tracked.Flags, EActorTrackFlags::BoundingBox))
        {
            FVector Origin, Extent;
            Actor->GetActorBounds(false, Origin, Extent);

            TSharedPtr<FJsonObject> BBoxObject = MakeShared<FJsonObject>();

            TArray<TSharedPtr<FJsonValue>> OriginArray;
            OriginArray.Add(MakeShared<FJsonValueNumber>(Origin.X));
            OriginArray.Add(MakeShared<FJsonValueNumber>(Origin.Y));
            OriginArray.Add(MakeShared<FJsonValueNumber>(Origin.Z));
            BBoxObject->SetArrayField(TEXT("origin"), OriginArray);

            TArray<TSharedPtr<FJsonValue>> ExtentArray;
            ExtentArray.Add(MakeShared<FJsonValueNumber>(Extent.X));
            ExtentArray.Add(MakeShared<FJsonValueNumber>(Extent.Y));
            ExtentArray.Add(MakeShared<FJsonValueNumber>(Extent.Z));
            BBoxObject->SetArrayField(TEXT("extent"), ExtentArray);

            ActorObject->SetObjectField(TEXT("bounding_box"), BBoxObject);

            // Local (unrotated, unscaled) box — lets a consumer build a tight oriented
            // 3D box from the exported transform, unlike the rotation-inflated world AABB.
            const FBox LocalBox = FSensorExportUtils::GetActorLocalBounds(Actor);
            FSensorExportUtils::WriteLocalBoundingBoxJson(ActorObject, LocalBox);
        }

        // Velocity (optional): the displacement since the previous capture over the MEASURED
        // interval since it (TimingInfo.IntervalNs — the same capture that set PreviousTransform).
        if (EnumHasAnyFlags(Tracked.Flags, EActorTrackFlags::Velocity))
        {
            TSharedPtr<FJsonObject> VelocityObject = MakeShared<FJsonObject>();

            if (Tracked.bHasPreviousTransform && TimingInfo.HasInterval())
            {
                const double Dt = TimingInfo.GetIntervalSeconds();

                // Linear velocity: position delta / dt (units/second)
                FVector PosDelta = CurrentTransform.GetLocation() - Tracked.PreviousTransform.GetLocation();
                FVector LinearVelocity = PosDelta / Dt;

                TArray<TSharedPtr<FJsonValue>> LinearArray;
                LinearArray.Add(MakeShared<FJsonValueNumber>(LinearVelocity.X));
                LinearArray.Add(MakeShared<FJsonValueNumber>(LinearVelocity.Y));
                LinearArray.Add(MakeShared<FJsonValueNumber>(LinearVelocity.Z));
                VelocityObject->SetArrayField(TEXT("linear"), LinearArray);

                // Angular velocity: rotation delta / dt (degrees/second)
                FRotator CurrentRot = CurrentTransform.Rotator();
                FRotator PreviousRot = Tracked.PreviousTransform.Rotator();
                FRotator RotDelta = (CurrentRot - PreviousRot).GetNormalized();
                FVector AngularVelocity(
                    RotDelta.Pitch / Dt,
                    RotDelta.Yaw / Dt,
                    RotDelta.Roll / Dt
                );

                TArray<TSharedPtr<FJsonValue>> AngularArray;
                AngularArray.Add(MakeShared<FJsonValueNumber>(AngularVelocity.X));
                AngularArray.Add(MakeShared<FJsonValueNumber>(AngularVelocity.Y));
                AngularArray.Add(MakeShared<FJsonValueNumber>(AngularVelocity.Z));
                VelocityObject->SetArrayField(TEXT("angular"), AngularArray);
            }
            else
            {
                // No previous pose, or no world time since it (the world's first capture, a
                // newly tracked actor, a second capture at the same world time): zero velocity.
                TArray<TSharedPtr<FJsonValue>> ZeroArray;
                ZeroArray.Add(MakeShared<FJsonValueNumber>(0.0));
                ZeroArray.Add(MakeShared<FJsonValueNumber>(0.0));
                ZeroArray.Add(MakeShared<FJsonValueNumber>(0.0));
                VelocityObject->SetArrayField(TEXT("linear"), ZeroArray);
                VelocityObject->SetArrayField(TEXT("angular"), ZeroArray);
            }

            ActorObject->SetObjectField(TEXT("velocity"), VelocityObject);
        }

        // Labeled sub-components, but ONLY the ones that moved.
        //
        // A part's world pose is (actor world pose) o (its relative transform). The
        // actor half is already written above, every frame; the relative half is
        // constant for rigid parts and changes only for articulated ones (a forklift's
        // forks raising). Writing it unconditionally would repeat an unchanging
        // transform for every labeled component of every actor, every frame — here
        // that is >1400 records/frame to say nothing happened.
        //
        // So: full pose on a component's FIRST appearance (in this recording, back after it
        // left, or under its actor's new name), thereafter only on change, or under a new id.
        // A component absent from a frame HOLDS ITS LAST EMITTED POSE until a frame's
        // `removed` lists it; absent before any emission means "at the relative_transform
        // reference in instance_map.json".
        // This makes a single frame file non-self-describing — the stream must be
        // replayed in frame order. That is a deliberate trade, taken because the only
        // structured consumer already loads every frame in sorted order before any
        // lookup, and because the instance_map reference pose anchors a partial capture.
        //
        // What the stream holds of each part is Tracked.WrittenParts: a part written under
        // another id than it has now is listed under the old one and written again (it has
        // no entry from here); one written and no longer among the actor's tracked
        // components is listed after the loop.
        bool bPartLeft = false;
        TArray<TSharedPtr<FJsonValue>> ComponentsArray;
        FTrackedComponentSet* ComponentSet = TrackedComponents.Find(Actor);
        int32 WrittenStillTracked = 0;
        if (ComponentSet)
        {
            for (int32 c = ComponentSet->Components.Num() - 1; c >= 0; --c)
            {
                FTrackedComponent& TrackedComp = ComponentSet->Components[c];

                USceneComponent* Component = TrackedComp.Component.Get();
                if (!Component)
                {
                    ComponentSet->Components.RemoveAtSwap(c);
                    continue;
                }

                const FObjectKey PartKey(Component);
                FTrackedPartWritten* Written = Tracked.WrittenParts.Find(PartKey);
                if (Written && Written->InstanceID != TrackedComp.InstanceID)
                {
                    // A host's id replaced by a world number is a renumbering whatever the numbering noted; otherwise
                    // the note says why (the table above), a host's own new id none: renumbered.
                    const ERsPartLeft* Why = PartLeaveReasons.Find(PartKey);
                    const bool bHostIdNumbered = TrackedComp.bForNumber && TrackedComp.bByHost
                        && Written->InstanceID == TrackedComp.HostInstanceID;
                    RemovedParts.Add({ Tracked.WrittenName, Written->InstanceID,
                        PartLeftWord(Why && !bHostIdNumbered ? *Why : ERsPartLeft::Renumbered) });
                    bPartLeft = true;
                    Tracked.WrittenParts.Remove(PartKey);
                    Written = nullptr;
                }
                WrittenStillTracked += Written ? 1 : 0;

                // Relative to the ACTOR, not to the component's immediate parent. Those
                // differ for a nested component (a fork hung off a skeletal mesh), and
                // instance_map.json's reference pose is actor-relative — two different
                // bases for the same quantity would silently misplace nested parts.
                const FTransform Relative =
                    Component->GetComponentTransform().GetRelativeTransform(CurrentTransform);

                // A rigged mesh changes SHAPE without moving — the skeleton animates while
                // the component's relative transform stays put — so pose alone is not a
                // sufficient change test. instance_map.json's component box is a
                // registration snapshot; this is what keeps it current for animated parts.
                const FBox LocalBox = Component->CalcBounds(FTransform::Identity).GetBox();
                if (Written
                    && LocalBox.Min.Equals(Written->LocalBox.Min, ComponentPoseEpsilonCm)
                    && LocalBox.Max.Equals(Written->LocalBox.Max, ComponentPoseEpsilonCm)
                    && !HasComponentPoseChanged(Written->Relative, Relative))
                {
                    continue;
                }

                FTrackedPartWritten& NowWritten = Written ? *Written : Tracked.WrittenParts.Add(PartKey);
                NowWritten.InstanceID = TrackedComp.InstanceID;
                NowWritten.Relative = Relative;
                NowWritten.LocalBox = LocalBox;

                TSharedPtr<FJsonObject> CompObject = MakeShared<FJsonObject>();
                CompObject->SetNumberField(TEXT("instance_id"),
                    static_cast<double>(TrackedComp.InstanceID));

                // Component-space box, same convention as instance_map.json's reference —
                // relative_transform carries it into the actor's frame.
                FSensorExportUtils::WriteLocalBoundingBoxJson(CompObject, LocalBox);

                TSharedPtr<FJsonObject> RelObject = MakeShared<FJsonObject>();

                const FVector RelLoc = Relative.GetLocation();
                TArray<TSharedPtr<FJsonValue>> RelLocArray;
                RelLocArray.Add(MakeShared<FJsonValueNumber>(RelLoc.X));
                RelLocArray.Add(MakeShared<FJsonValueNumber>(RelLoc.Y));
                RelLocArray.Add(MakeShared<FJsonValueNumber>(RelLoc.Z));
                RelObject->SetArrayField(TEXT("location"), RelLocArray);

                const FRotator RelRot = Relative.Rotator();
                TArray<TSharedPtr<FJsonValue>> RelRotArray;
                RelRotArray.Add(MakeShared<FJsonValueNumber>(RelRot.Pitch));
                RelRotArray.Add(MakeShared<FJsonValueNumber>(RelRot.Yaw));
                RelRotArray.Add(MakeShared<FJsonValueNumber>(RelRot.Roll));
                RelObject->SetArrayField(TEXT("rotation_pyr"), RelRotArray);

                const FVector RelScale = Relative.GetScale3D();
                TArray<TSharedPtr<FJsonValue>> RelScaleArray;
                RelScaleArray.Add(MakeShared<FJsonValueNumber>(RelScale.X));
                RelScaleArray.Add(MakeShared<FJsonValueNumber>(RelScale.Y));
                RelScaleArray.Add(MakeShared<FJsonValueNumber>(RelScale.Z));
                RelObject->SetArrayField(TEXT("scale"), RelScaleArray);

                CompObject->SetObjectField(TEXT("relative_transform"), RelObject);
                ComponentsArray.Add(MakeShared<FJsonValueObject>(CompObject));
            }
        }

        // A written part no longer among the actor's tracked components (its entry went, or its component is
        // destroyed) leaves: listed under the id its last record carried.
        if (Tracked.WrittenParts.Num() > WrittenStillTracked)
        {
            TSet<FObjectKey> StillTracked;
            if (ComponentSet)
            {
                for (const FTrackedComponent& TrackedComp : ComponentSet->Components)
                {
                    StillTracked.Add(FObjectKey(TrackedComp.Component.Get()));
                }
            }
            for (auto It = Tracked.WrittenParts.CreateIterator(); It; ++It)
            {
                if (StillTracked.Contains(It.Key()))
                {
                    continue;
                }
                const ERsPartLeft* Why = PartLeaveReasons.Find(It.Key());
                RemovedParts.Add({ Tracked.WrittenName, It.Value().InstanceID,
                    It.Key().ResolveObjectPtr() == nullptr ? DestroyedWord
                        : PartLeftWord(Why ? *Why : ERsPartLeft::Unregistered) });
                bPartLeft = true;
                It.RemoveCurrent();
            }
        }

        // Omit the key entirely when nothing moved — an empty array would read as
        // "this actor has no tracked components", which is a different claim.
        if (ComponentsArray.Num() > 0)
        {
            ActorObject->SetArrayField(TEXT("components"), ComponentsArray);
        }

        // Update previous transform for next frame
        Tracked.PreviousTransform = CurrentTransform;
        Tracked.bHasPreviousTransform = true;

        // Emit only if this record differs from the last one emitted for this actor.
        // See FTrackedActor::PreviousSerialized for why the comparison is exact.
        // A record that writes parts in a frame where a part of this actor left is emitted whatever the last one
        // said: a reader reads the removals first, so a part written again under an id that just left (or the same
        // record as the last one, a part back) would otherwise be lost to it.
        //
        // NOTE the ordering: velocity above is derived from PreviousTransform, which is
        // updated every frame regardless of whether the record is emitted. Skipping the
        // WRITE must not skip the bookkeeping, or a resumed actor would report a velocity
        // computed against a stale pose.
        FString Serialized = RS::Json::Serialize(ActorObject.ToSharedRef());

        const bool bMustWrite = bPartLeft && ComponentsArray.Num() > 0;
        if (!bMustWrite && Tracked.bHasPreviousSerialized && Tracked.PreviousSerialized == Serialized)
        {
            continue;
        }

        Tracked.PreviousSerialized = MoveTemp(Serialized);
        Tracked.bHasPreviousSerialized = true;
        Tracked.WrittenName = ActorName;

        ActorsArray.Add(MakeShared<FJsonValueObject>(ActorObject));
    }

    RootObject->SetArrayField(TEXT("actors"), ActorsArray);

    // `removed`, on EVERY frame, after `actors` and before `properties` (the comment above this function). The notes
    // NotePartLeaving kept for this frame are spent.
    RootObject->SetObjectField(TEXT("removed"), RemovedToJson(RemovedActors, RemovedParts));
    PartLeaveReasons.Empty();

    // `properties`, on EVERY frame (RS ADR-0047 decision 3): first the plugin's own entry — `rs.context`,
    // the context values held now (`{}` when none), and `rs.environment`, the world's environment state
    // now (RS ADR-0048 decision 11) — then each property tracker's. Unlike `actors`, never
    // delta-compressed: read each frame as written; nothing carries forward.
    TSharedPtr<FJsonObject> PropertiesObject = MakeShared<FJsonObject>();
    {
        // NOTE: the keys go out in the order they are added. The engine writes an object's members in
        // its Values TMap's order (Ref: UE 5.8 Json/Public/Serialization/JsonSerializer.h:271,
        // GenerateKeyArray, pushed in reverse onto the writer's stack), and a TMap that was only ever
        // added to iterates in insertion order. A fresh object filled from the sorted entries
        // (CollectContext) writes sorted keys, whatever order the values were declared in.
        // Test: RealisticSensors.Context.Frame.KeysSorted.
        TArray<FRsContextEntry> Context;
        CollectContext(Context, /*bEveryHeldKey*/ false);
        TSharedRef<FJsonObject> ContextObject = MakeShared<FJsonObject>();
        for (const FRsContextEntry& Entry : Context)
        {
            ContextObject->SetStringField(Entry.Key, Entry.Value);
        }
        // The very object get_environment {} returns (one writer, RS::Thermal::EnvFormat::StateToJson,
        // keys sorted at every level). A world with no thermal subsystem still writes the entry: the
        // world layer of a default-constructed profile and "volumes": {}.
        // Tests: RealisticSensors.Thermal.EnvRecording.*.
        const UWorld* EnvWorld = GetWorld();
        TArray<const AWeatherEnvironmentVolume*> LeftOut;
        TSharedRef<FJsonObject> EnvironmentObject = RS::Thermal::EnvFormat::StateToJson(
            EnvWorld ? EnvWorld->GetSubsystem<UThermalWorldSubsystem>() : nullptr, LeftOut);
        for (const AWeatherEnvironmentVolume* Vol : LeftOut)
        {
            if (EnvLeftOutVolumesSaid.Contains(Vol)) { continue; }
            EnvLeftOutVolumesSaid.Add(Vol);
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("SensorWorldSubsystem: weather volume '%s' (%s) shares its name with another registered volume and is left "
                     "out of TrackedActors' properties.rs.environment (said once per session; RS ADR-0048 decision 2: give each "
                     "a distinct RS_Name tag)"), *RS::Thermal::EnvFormat::VolumeName(Vol), *Vol->GetPathName());
        }
        // "context" < "environment": added in sorted order (the NOTE above).
        TSharedRef<FJsonObject> PluginObject = MakeShared<FJsonObject>();
        PluginObject->SetObjectField(TEXT("context"), ContextObject);
        PluginObject->SetObjectField(TEXT("environment"), EnvironmentObject);
        PropertiesObject->SetObjectField(ReservedPropertiesKey, PluginObject);
    }
    const FRsNameWrite TrackerWrite = FRsNameRegistry::WriteBy(ERsNameWriter::PropertyTracker, Driver, *this);

    for (int32 i = RegisteredPropertyTrackers.Num() - 1; i >= 0; --i)
    {
        APropertyTrackerActor* Tracker = RegisteredPropertyTrackers[i].Get();

        // Remove invalid trackers
        if (!Tracker)
        {
            RegisteredPropertyTrackers.RemoveAtSwap(i);
            continue;
        }

        // Skip excluded trackers. NOTE: the flag is read HERE, per capture: a tracker whose
        // bExcludeFromCapture is cleared mid-session is recorded in the ledger at its first written
        // capture (NameForWriting below), and judged from there.
        if (Tracker->bExcludeFromCapture)
        {
            continue;
        }

        // A tracker written under `rs` would replace the plugin's entry (FJsonObject keys ignore
        // case): refused, before its name is recorded (RS ADR-0047 decision 2).
        if (RefuseReservedTrackerName(Tracker))
        {
            continue;
        }

        // Gather values
        Tracker->ClearTrackedValues();
        Tracker->GatherTrackedValues();

        // Build JSON object for this tracker
        const TMap<FString, FTrackedValue>& Values = Tracker->GetTrackedValues();
        if (Values.Num() == 0)
        {
            continue;
        }

        TSharedPtr<FJsonObject> TrackerObject = MakeShared<FJsonObject>();
        for (const auto& Pair : Values)
        {
            SetNestedJsonValue(TrackerObject, Pair.Key, TrackedValueToJson(Pair.Value));
        }

        PropertiesObject->SetObjectField(FRsNameRegistry::NameForWriting(Tracker, TrackerWrite), TrackerObject);
    }

    RootObject->SetObjectField(TEXT("properties"), PropertiesObject);

    // Serialize to JSON string
    FString OutputString = RS::Json::Serialize(RootObject.ToSharedRef());

    FSensorOutput::EmitSession(*this, FSensorOutput::MakeSessionFrameRecord(
        Driver.GetSessionRoot(), TimingInfo, TEXT("TrackedActors"), TEXT("json"),
        FSensorPayload::MakeText(MoveTemp(OutputString))));

    // From now on this session's TrackedActors carries the context: a controller capture beside it
    // is no longer warned of (NoteControllerCapture, RS ADR-0047 decision 8).
    bTrackedActorsFrameBuilt = true;
}
