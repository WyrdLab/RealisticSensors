// USemanticSegmentationSensor's instance registry: auto-labeling from actor tags, instance id assignment,
// and the rescan of a changed or removed actor.

#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Control/SensorCaptureDriver.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/RsNameRegistry.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/LogCategories.h"
#include "Utilities/RsActorOrder.h"
#include "Components/MeshComponent.h"
#include "EngineUtils.h"

namespace
{
    /** A record's part class and owner (RS ADR-0052), from the world's record of Mesh, with their names in Palette
     *  (empty for a class it does not list). */
    void SetPartAndOwnerOfMesh(FInstanceInfo& Info, const USensorWorldSubsystem* Subsystem, const UMeshComponent* Mesh,
        const USemanticPaletteAsset* Palette)
    {
        uint8 Owner = 0;
        const bool bOwnerTagged = Subsystem && Subsystem->OwnerClassOf(Mesh, Owner);
        Info.PartClassID = Subsystem ? Subsystem->PartClassOf(Mesh) : 0;
        Info.PartClassName = Palette ? Palette->GetClassNameForID(Info.PartClassID) : FString();
        Info.bOwnerTagged = bOwnerTagged;
        Info.OwnerClassID = bOwnerTagged ? Owner : 0;
        Info.OwnerClassName = bOwnerTagged && Palette ? Palette->GetClassNameForID(Owner) : FString();
    }
}

// ============================================================================
// Auto-Labeling
// ============================================================================

void USemanticSegmentationSensor::AutoLabelActorsFromTags()
{
    // The world labels (RS ADR-0051: one writer). This asks it to label every mesh from its tags again, and is honoured
    // while this sensor is a started label reader; otherwise nothing is labelled (the world says so at Verbose).
    UWorld* World = GetWorld();
    USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!Subsystem)
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("AutoLabelActorsFromTags: No world available"));
        return;
    }
    Subsystem->RequestRelabelWorld(this);
    NoteUnlistedClassesOfTheWorld();
}

void USemanticSegmentationSensor::NoteUnlistedClassesOfTheWorld()
{
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!Subsystem || !bIsInitialized)
    {
        return;
    }
    TArray<TPair<uint8, const AActor*>> Classes;
    Subsystem->CollectLabelledClasses(Classes);
    for (const TPair<uint8, const AActor*>& Pair : Classes)
    {
        NoteUnlistedClass(Pair.Key, Pair.Value);
    }
}

// ============================================================================
// Instance ID Assignment
// ============================================================================

void USemanticSegmentationSensor::AssignInstanceIDs()
{
    if (!bIsInitialized)
    {
        return;   // a sensor not started numbers nothing (InitializeSensor runs this)
    }
    if (!bInstancesAtStart)
    {
        // RS ADR-0052: only a sensor started with instance output on asks the world for its numbers (a rescan of one
        // switched on since would make it a reader with no second target, and lose every frame drawn twice).
        UE_LOG(LogRealisticSensors, Log,
            TEXT("AssignInstanceIDs: '%s' was started with instance output off: it reads no instance numbers until it "
                 "is started again"), *GetSensorName());
        return;
    }
    UWorld* World = GetWorld();
    if (!World)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("AssignInstanceIDs: No world available"));
        return;
    }

    // TODO(scope): a mid-session Rescan() (rescan_sensor / rescan_world) lands here and
    // restarts the ID counters: every record is rebuilt under NEW numbering, so the frames
    // this session already exported decode against renumbered records (the map is only
    // correct from the rescan on). Needs the rebuild to keep existing actors' IDs.
    //
    // This rebuilds from scratch and restarts the ID counters at 1, so pose-tracking
    // registrations made against the PREVIOUS numbering have to go first. Leaving them
    // would point a stale entry at an ID that now belongs to a different component —
    // an actor's forks reported under a cylinder's instance ID. The numbers are the world's
    // (USensorWorldSubsystem::NumberInstances, RS ADR-0051): it unregisters and numbers again from 1 for this sensor's
    // first call, and again at a later one when no other sensor reads its numbers; otherwise this reads them.
    USensorWorldSubsystem* Subsystem = World->GetSubsystem<USensorWorldSubsystem>();

    InstanceMap.Empty();
    ActorMap.Empty();
    ActorToActorID.Empty();
    if (!Subsystem || !Subsystem->NumberInstances(this))
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("AssignInstanceIDs: '%s' is not one of its world's label readers: no instance numbers to read"),
            *GetSensorName());
        return;
    }

    // NOTE: a mesh's class is the world's record (LabelClassOf), never the stencil, which holds a lent number inside an
    // instance reader's capture (RS ADR-0051, ADR-0052).
    // Name order, not load order: the ids must not move when a map moves (Utilities/RsActorOrder.h).
    for (AActor* Actor : FRsActorOrder::SortedActors(World))
    {
        RegisterActorInstances(Actor, /*RegisteredFrame=*/0);
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("AssignInstanceIDs: Assigned %d instance IDs across %d actors (per-component)"),
        InstanceMap.Num(), ActorMap.Num());
}

FString USemanticSegmentationSensor::RegisteredName(const AActor* Actor) const
{
    // A WRITE exactly when the instance map can reach a file: its records are open (InitializeSensor
    // opens them and writes the map, in a session or not; a session end closes them; the next
    // session's start reopens them and RebaseRecordsToSession reads every name again).
    if (bInstancesAtStart && bSessionRecordsOpen)
    {
        return FRsNameRegistry::NameForWriting(Actor,
            FRsNameRegistry::WriteBySensor(ERsNameWriter::SegmentationInstance, this));
    }
    // NOTE: records closed: written into no file until a session opens them; RebaseRecordsToSession
    // records it then.
    return FRsNameRegistry::NameForLookup(Actor);
}

bool USemanticSegmentationSensor::RegisterActorInstances(AActor* Actor, int64 RegisteredFrame)
{
    if (!Actor)
    {
        return false;
    }

    TArray<UMeshComponent*> MeshComponents;
    Actor->GetComponents<UMeshComponent>(MeshComponents);

    TArray<UMeshComponent*> LabeledMeshes;
    for (UMeshComponent* Mesh : MeshComponents)
    {
        if (IsLabeledMesh(Mesh))
        {
            LabeledMeshes.Add(Mesh);
        }
    }

    if (LabeledMeshes.Num() == 0)
    {
        return false;
    }

    UWorld* World = GetWorld();
    USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;

    // The actor id is the world's (RS ADR-0051): every sensor exports the same one for an actor.
    const uint32 ActorID = Subsystem ? Subsystem->ActorIDOf(Actor) : 0;
    if (ActorID == 0)
    {
        return false;
    }

    FSegActorInfo ActorInfo;
    ActorInfo.ActorID = ActorID;
    ActorInfo.ActorName = RegisteredName(Actor);
    ActorInfo.RegisteredFrame = RegisteredFrame;
    ActorInfo.InitialTransform = Actor->GetActorTransform();

    FVector Origin, Extent;
    Actor->GetActorBounds(false, Origin, Extent);
    ActorInfo.BoundingBoxExtent = Extent;
    ActorInfo.BoundingBoxLocal = FSensorExportUtils::GetActorLocalBounds(Actor);

    const FTransform ActorTransform = Actor->GetActorTransform();

    // One instance per LABELED COMPONENT, so a multi-class actor (forklift body / forks /
    // pallet) keeps every class it was authored with. The numbers are the world's (RS
    // ADR-0051): it holds each mesh's number in its own record (InstanceIDOfMesh) and
    // registered the meshes as tracked components when it numbered the actor.
    for (UMeshComponent* Mesh : LabeledMeshes)
    {
        const uint8 ComponentClassID = LabelClassOf(Mesh);
        const uint32 InstanceID = Subsystem ? Subsystem->InstanceIDOfMesh(Mesh) : 0;
        if (InstanceID == 0)
        {
            // Past the world's limit: no instance. The world said so in one Warning with the count (RS ADR-0052; the
            // plan's item 12), so nothing is said here per mesh.
            continue;
        }

        FInstanceInfo Info;
        Info.InstanceID = InstanceID;
        Info.ActorID = ActorID;
        Info.ClassID = ComponentClassID;
        Info.ComponentName = Mesh->GetName();
        Info.ClassName = WorldLabelPalette() ? WorldLabelPalette()->GetClassNameForID(ComponentClassID) : FString();
        SetPartAndOwnerOfMesh(Info, Subsystem, Mesh, WorldLabelPalette());
        Info.RegisteredFrame = RegisteredFrame;

        // The component's own box, in COMPONENT space (identity transform => the
        // raw local geometry, unscaled) — not actor space. RelativeTransform below
        // is what carries it into the actor's frame, and TrackedActors carries the
        // actor's frame into the world.
        Info.BoundingBoxLocal = Mesh->CalcBounds(FTransform::Identity).GetBox();
        Info.RelativeTransform = Mesh->GetComponentTransform().GetRelativeTransform(ActorTransform);

        InstanceMap.Add(InstanceID, Info);
        ActorInfo.InstanceIDs.Add(InstanceID);
        ActorInfo.WornIDs.Add(InstanceID);
    }

    FSegActorPeriod Period;
    Period.StartFrame = RegisteredFrame;
    ActorInfo.Periods.Add(Period);
    ActorInfo.bActive = true;

    ActorMap.Add(ActorID, ActorInfo);
    ActorToActorID.Add(Actor, ActorID);

    // Auto-tag Movable actors for per-frame tracking
    if (Config.bAutoTrackInstances && Actor->IsRootComponentMovable())
    {
        // The world adds the tag (RS ADR-0051: the one writer of what RS puts on an actor for its labels).
        if (Subsystem)
        {
            Subsystem->MarkActorTracked(Actor);
        }

        // NOTE: no RS_Name tag is added. An untagged actor is exported under its FName already
        // (ActorInfo.ActorName above is RegisteredName's: the export name), so a `RS_Name:<FName>`
        // stamp changed no name — and made an actor nobody named read as named: the actor-name audit
        // (FRsActorNames) then no longer saw it as untagged.
        // Test: RealisticSensors.Segmentation.RegistrationAddsNoRsNameTag.
    }

    // Verbose: every instance reader registers every labelled actor again at each start and quiet session start (one
    // line per actor per reader); the map holds the same.
    UE_LOG(LogRealisticSensors, Verbose,
        TEXT("  Actor %d: '%s' -> %d instance(s) (per-component) frame=%lld"),
        ActorID, *ActorInfo.ActorName, ActorInfo.InstanceIDs.Num(), RegisteredFrame);

    return true;
}

bool USemanticSegmentationSensor::IsLabeledMesh(const UMeshComponent* Mesh)
{
    // Labels come only from tags, through the world (RS ADR-0051 decision 3): a stencil typed by hand is no label.
    return LabelClassOf(Mesh) > 0;
}

bool USemanticSegmentationSensor::ActorCarriesLabelTag(const AActor* Actor, const FString& TagPrefix)
{
    if (!Actor || TagPrefix.IsEmpty()) { return false; }

    for (const FName& Tag : Actor->Tags)
    {
        if (FSensorExportUtils::IsRsTagKey(Tag.ToString(), TagPrefix))
        {
            return true;
        }
    }

    TArray<UMeshComponent*> MeshComponents;
    Actor->GetComponents<UMeshComponent>(MeshComponents);
    for (const UMeshComponent* Mesh : MeshComponents)
    {
        for (const FName& Tag : Mesh->ComponentTags)
        {
            if (FSensorExportUtils::IsRsTagKey(Tag.ToString(), TagPrefix))
            {
                return true;
            }
        }
    }
    return false;
}

void USemanticSegmentationSensor::GetRegisteredActors(TArray<AActor*>& OutActors) const
{
    for (const TPair<TWeakObjectPtr<AActor>, uint32>& Pair : ActorToActorID)
    {
        AActor* Actor = Pair.Key.Get();
        const FSegActorInfo* Info = ActorMap.Find(Pair.Value);
        if (Actor && Info && Info->bActive)
        {
            OutActors.Add(Actor);
        }
    }
}

void USemanticSegmentationSensor::GetRecordedActors(TArray<AActor*>& OutActors) const
{
    for (const TPair<TWeakObjectPtr<AActor>, uint32>& Pair : ActorToActorID)
    {
        if (AActor* Actor = Pair.Key.Get())
        {
            OutActors.Add(Actor);
        }
    }
}

void USemanticSegmentationSensor::RegisterInstanceActor(AActor* Actor)
{
    // A sensor not started registers nothing: it would label, number and write instance_map.json outside any start.
    // InitializeSensor's AssignInstanceIDs registers every labelled mesh.
    if (!bIsInitialized)
    {
        return;
    }
    // RS ADR-0052: whether it reads instances is decided at the start; one that does keeps its records whatever its
    // live switch says, so a frame drawn with instances after the switch goes on again finds every id in its map.
    // Test: RealisticSensors.Segmentation.Instances.SpawnWhileSwitchedOffIsInTheMapWhenSwitchedOnAgain.
    if (!Actor || !bInstancesAtStart)
    {
        return;
    }

    // Known actor? Either it is still active (nothing to do) or it was untagged and is
    // now being re-tagged, in which case it keeps its actor_id.
    if (const uint32* KnownID = ActorToActorID.Find(Actor))
    {
        const FSegActorInfo* Known = ActorMap.Find(*KnownID);
        if (Known && Known->bActive)
        {
            UE_LOG(LogRealisticSensors, Verbose,
                TEXT("RegisterInstanceActor: '%s' already registered (actor %d)"),
                *Actor->GetName(), *KnownID);
            return;
        }

        AutoLabelActor(Actor);
        if (ReactivateActorInstances(Actor, GetRecordingFrameNumber()))
        {
            MarkInstanceMapDirty();
        }
        return;
    }

    // Label first, register second. AutoLabelActor is THE labeling rule — actor tags
    // then component tags, with an actor tag suppressing the component pass. This used
    // to be a third inline copy that scanned actor tags only, which meant a
    // component-tagged actor arriving here unlabeled stayed unlabeled. Callers that
    // already labeled (RescanActor) lose nothing: the call is idempotent.
    AutoLabelActor(Actor);

    if (!RegisterActorInstances(Actor, /*RegisteredFrame=*/GetRecordingFrameNumber()))
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("RegisterInstanceActor: '%s' has no labeled meshes (no CustomDepth stencil). Skipping."),
            *Actor->GetName());
        return;
    }

    // Mid-recording tracking: the subsystem discovers RS_Track actors at StartRecording,
    // so an actor tagged after that point has to announce itself.
    if (Config.bAutoTrackInstances && Actor->IsRootComponentMovable())
    {
        if (UWorld* World = GetWorld())
        {
            if (USensorWorldSubsystem* Subsystem = World->GetSubsystem<USensorWorldSubsystem>())
            {
                Subsystem->RegisterTrackedActor(Actor);
            }
        }
    }

    // Written at the next flush, with whatever else this tick changed.
    MarkInstanceMapDirty();
}

// ============================================================================
// Lifecycle / Rescan
// ============================================================================

bool USemanticSegmentationSensor::AutoLabelActor(AActor* Actor)
{
    // The world labels the actor from its tags (RS ADR-0051: one writer, one copy of the rule in
    // USensorWorldSubsystem::RelabelActor): actor tags first, then COMPONENT tags, an actor tag hiding its meshes' own.
    // This asks it to (honoured while this sensor is a started label reader; spent when the world's dispatch has just
    // labelled the actor), then reads what it labelled.
    // NOTE: the component pass is load-bearing: every actor that appears after the start is labelled only through the
    // per-actor route, and a component-tagged actor (BP_ForkLift: three classes on one actor) must keep its classes
    // there as it does at the start (found 2026-08-04).
    UWorld* World = Actor ? GetWorld() : nullptr;
    USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!Subsystem) { return false; }
    Subsystem->RequestRelabelActor(Actor, this);
    TArray<UMeshComponent*> Labeled;
    Subsystem->TagLabelledMeshes(Actor, Labeled);
    for (const UMeshComponent* Mesh : Labeled)
    {
        NoteUnlistedClass(Subsystem->ClassOfMesh(Mesh), Actor);
    }
    return Labeled.Num() > 0;
}

void USemanticSegmentationSensor::NoteUnlistedClass(int32 ClassID, const AActor* Actor)
{
    // NOTE: a class the palette does not list is labelled as asked, and the class output carries it; only the
    // colourised output (and the live view) paints it black, from the palette's colour table (BuildColorLUT). Stage map
    // S09 labels 50, 60-64, 100, 200, 210 and 220 beside the default palette's 0-28, and its colourised pictures were
    // black with nothing said. The owner, 2026-11-15: warn, change no picture. A sensor not started does not warn
    // (its scan runs again at its start, which says it then). RS ADR-0050 decision 6.
    // Tests: RealisticSensors.Segmentation.UnlistedClass.*.
    const USemanticPaletteAsset* Palette = WorldLabelPalette();
    if (!bIsInitialized || ClassID <= 0 || !Palette || WarnedUnlistedClasses.Contains(ClassID))
    {
        return;
    }
    if (Palette->Classes.ContainsByPredicate([ClassID](const FSemanticClassEntry& Entry) { return Entry.ClassID == ClassID; }))
    {
        return;
    }
    WarnedUnlistedClasses.Add(ClassID);
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("SemanticSegmentationSensor '%s': class %d (on actor '%s', perhaps others) is not in its palette '%s': the "
             "colourised output paints it black; the class output is unaffected. Said once per class per start."),
        *GetSensorName(), ClassID, *GetNameSafe(Actor), *Palette->PaletteName);
}

int64 USemanticSegmentationSensor::GetRecordingFrameNumber() const
{
    // The frame counter of the driver that drives this sensor's captures (RS ADR-0039 decision
    // 5) — the number its session's frames carry: for the world recorder the base TrackedActors
    // stamps, for a controller its own counter. NOT FramesExported — that is this sensor's own
    // exported-frame counter and runs on a different, offset sequence (measured: TrackedActors
    // 0..449 against sensor frames 1..448). Every lifecycle number a consumer will compare
    // against the stream has to come from here or the comparison is silently meaningless.
    // Test: RealisticSensors.DrivenBy.SegLifetimesInControllerFrames.
    if (const FSensorCaptureDriver* Driver = FSensorInterfaceUtils::FindCaptureDriver(this))
    {
        return Driver->GetFrameNumber();
    }
    // Nothing drives it (Manual, or Group with no controller): its frames carry the numbers its
    // caller hands PerformCapture, and so do its files. The next one is not known until the
    // caller captures; this is the smallest it can be when the caller numbers its frames upward
    // — and that is all a lifetime needs: [start_frame, end_frame) then holds exactly the frames
    // captured while the actor was live, whatever step the caller counts in.
    // DEBT: a caller whose frame numbers do not go up gets lifetimes that do not bound its
    // frames; the proper version needs a Manual owner that announces the next frame number.
    // Test: RealisticSensors.DrivenBy.SegLifetimesOfManualSensorInCallerFrames.
    return GetNextFrameNumberLowerBound();
}

void USemanticSegmentationSensor::CloseActorPeriod(AActor* Actor, const TCHAR* EndReason)
{
    // Records are CLOSED, never removed. Frames already exported reference this actor's
    // instance IDs; deleting the records would leave those pixels resolving to nothing,
    // which a consumer cannot tell apart from a corrupt capture.
    if (!Actor) { return; }

    const uint32* ActorIDPtr = ActorToActorID.Find(Actor);
    if (!ActorIDPtr) { return; }

    FSegActorInfo* ActorInfo = ActorMap.Find(*ActorIDPtr);
    if (!ActorInfo || !ActorInfo->bActive) { return; }

    if (ActorInfo->Periods.Num() > 0)
    {
        FSegActorPeriod& Open = ActorInfo->Periods.Last();
        Open.EndFrame = GetRecordingFrameNumber();
        Open.EndReason = EndReason;
    }
    ActorInfo->bActive = false;

    UE_LOG(LogRealisticSensors, Verbose,
        TEXT("SemanticSeg: closed actor %d ('%s') at frame %lld — %s"),
        *ActorIDPtr, *ActorInfo->ActorName, GetRecordingFrameNumber(), EndReason);
}

bool USemanticSegmentationSensor::LabelsMatchRegistration(AActor* Actor) const
{
    const uint32* ActorIDPtr = ActorToActorID.Find(Actor);
    const FSegActorInfo* ActorInfo = ActorIDPtr ? ActorMap.Find(*ActorIDPtr) : nullptr;
    if (!ActorInfo) { return false; }

    TArray<UMeshComponent*> Labeled;
    Actor->GetComponents<UMeshComponent>(Labeled);
    Labeled.RemoveAll([](const UMeshComponent* Mesh) { return LabelClassOf(Mesh) == 0; });
    if (Labeled.Num() == 0) { return false; }

    // Each labeled mesh wears now the number it wore when the actor's period opened, and this actor's record
    // of that number says what the mesh is now (name, class, part class, owner). Any change of what a mesh is takes
    // another number in the world (a class, a part tag edited under an actor tag, an actor tag added or removed, and a
    // tag edited back, which puts the mesh back on its key's first number): RS ADR-0052.
    // Tests: RealisticSensors.Labels.Records.PartRetagMintsANewNumber, .PartTagEditedBackTakesItsFirstNumberAgain,
    // .ActorTagAddedThenRemovedPutsPartsBackOnTheirOwnNumbers, .OwnerChangeAloneTakesANewNumber.
    // FIXME: an actor with a mesh past the world's limit of instance numbers never matches its registration (that mesh
    // has no number and no record), so every rescan of that actor closes its period and opens another; an actor whose
    // every mesh is past the limit gets an actors[] entry with no instance. Only past 65,279 numbers. The proper
    // version leaves a mesh with no number out of the match and out of the registration's count.
    const UWorld* World = Actor->GetWorld();
    const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    TArray<uint32> Worn;
    for (const UMeshComponent* Mesh : Labeled)
    {
        const uint32 InstanceID = Subsystem ? Subsystem->InstanceIDOfMesh(Mesh) : 0;
        const FInstanceInfo* Info = ActorInfo->InstanceIDs.Contains(InstanceID) ? InstanceMap.Find(InstanceID) : nullptr;
        uint8 Owner = 0;
        const bool bOwnerTagged = Subsystem && Subsystem->OwnerClassOf(Mesh, Owner);
        if (!Info || Info->ComponentName != Mesh->GetName() || Info->ClassID != LabelClassOf(Mesh)
            || Info->PartClassID != Subsystem->PartClassOf(Mesh) || Info->bOwnerTagged != bOwnerTagged
            || (bOwnerTagged && Info->OwnerClassID != Owner))
        {
            return false;
        }
        Worn.Add(InstanceID);
    }
    TArray<uint32> WornAtOpen = ActorInfo->WornIDs;
    Worn.Sort();
    WornAtOpen.Sort();
    return Worn == WornAtOpen;
}

bool USemanticSegmentationSensor::ReactivateActorInstances(AActor* Actor, int64 Frame)
{
    // Re-tagging keeps the SAME actor_id. actor_name is the join key between TrackedActors
    // and instance_map.json, so a second record under the same name would make that join
    // ambiguous — a consumer would find two candidates for a frame and no rule to pick.
    if (!Actor) { return false; }

    const uint32* ActorIDPtr = ActorToActorID.Find(Actor);
    if (!ActorIDPtr) { return false; }

    FSegActorInfo* ActorInfo = ActorMap.Find(*ActorIDPtr);
    if (!ActorInfo) { return false; }

    UWorld* World = GetWorld();
    USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    const FTransform ActorTransform = Actor->GetActorTransform();

    int32 Reused = 0, Minted = 0;
    // Re-attach every labeled mesh under the number the world gave it (RS ADR-0051, ADR-0052): the number
    // its key (name, class, part class, owner) had before where there was one, else a fresh one, rather than identity
    // it no longer has a claim to. A number this actor's records hold is reused (its record is true: the key decides
    // the number); another gets a record.
    TArray<UMeshComponent*> MeshComponents;
    Actor->GetComponents<UMeshComponent>(MeshComponents);
    ActorInfo->WornIDs.Reset();   // the numbers of the period this opens

    for (UMeshComponent* Mesh : MeshComponents)
    {
        const uint8 ComponentClassID = LabelClassOf(Mesh);
        if (ComponentClassID == 0)
        {
            continue;
        }

        const FString ComponentName = Mesh->GetName();

        const uint32 InstanceID = Subsystem ? Subsystem->InstanceIDOfMesh(Mesh) : 0;
        if (InstanceID == 0)
        {
            continue;   // the world numbers every labelled mesh while this sensor reads its numbers
        }
        if (!ActorInfo->InstanceIDs.Contains(InstanceID) || !InstanceMap.Contains(InstanceID))
        {
            FInstanceInfo Info;
            Info.InstanceID = InstanceID;
            Info.ActorID = ActorInfo->ActorID;
            Info.ClassID = ComponentClassID;
            Info.ComponentName = ComponentName;
            Info.ClassName = WorldLabelPalette() ? WorldLabelPalette()->GetClassNameForID(ComponentClassID) : FString();
            SetPartAndOwnerOfMesh(Info, Subsystem, Mesh, WorldLabelPalette());
            Info.RegisteredFrame = Frame;
            Info.BoundingBoxLocal = Mesh->CalcBounds(FTransform::Identity).GetBox();
            Info.RelativeTransform = Mesh->GetComponentTransform().GetRelativeTransform(ActorTransform);
            InstanceMap.Add(InstanceID, Info);
            ActorInfo->InstanceIDs.Add(InstanceID);
            ++Minted;
        }
        else
        {
            ++Reused;
        }
        ActorInfo->WornIDs.Add(InstanceID);
    }

    if (Reused == 0 && Minted == 0)
    {
        return false;   // nothing labeled; leave it closed
    }

    FSegActorPeriod Period;
    Period.StartFrame = Frame;
    ActorInfo->Periods.Add(Period);
    ActorInfo->bActive = true;
    // Back in the instance map: its name read as a registration reads it (RegisteredName) — a WRITE
    // with the running session's key when the map's records are open. An actor inactive at the
    // session's start was not re-read by RebaseRecordsToSession, so without this the map would carry
    // a name no write of this session recorded.
    // Test: RealisticSensors.Names.Report.ReactivatedSegmentationActorIsShared.
    ActorInfo->ActorName = RegisteredName(Actor);

    UE_LOG(LogRealisticSensors, Log,
        TEXT("SemanticSeg: re-tagged actor %d ('%s') at frame %lld — reused %d instance(s), "
             "minted %d; period %d"),
        ActorInfo->ActorID, *ActorInfo->ActorName, Frame, Reused, Minted,
        ActorInfo->Periods.Num());
    return true;
}

void USemanticSegmentationSensor::Rescan()
{
    // The world labels (RS ADR-0051): a request, honoured while this sensor is a started label reader. A sensor not
    // started labels nothing and registers nothing (below).
    AutoLabelActorsFromTags();
    // Instance registration waits for init, as in RescanActor (same reasons): rescan_world reaches every
    // sensor in the world, and an idle one must not renumber instances from its own counters, re-stamp
    // the meshes or rewrite a closed session's instance_map.json. InitializeSensor runs AssignInstanceIDs.
    if (bIsInitialized && bInstancesAtStart)   // RS ADR-0052: decided at the start, whatever the live switch says
    {
        AssignInstanceIDs();
        MarkInstanceMapDirty();

        // A full rescan is an explicit request (rescan_sensor / rescan_world): its result
        // is on disk when it returns, not a tick later — unless an earlier write is failing
        // and inside its retry interval, when it lands with the next retry.
        FlushDeferredMetadata();
    }
}

void USemanticSegmentationSensor::RebuildInstanceRecords()
{
    // NOTE: in memory only: the world numbers again only while every reader's records are closed (between sessions).
    // The starting session's start writes the map of each sensor it takes in (OnRecordingSessionStarted); a sensor it
    // does not take in owes one, written at its next capture (CaptureFrame), whose pictures carry the new numbers.
    if (bIsInitialized && bInstancesAtStart)   // RS ADR-0052: decided at the start
    {
        AssignInstanceIDs();
        bMapOwedAfterRenumbering = true;
    }
}

void USemanticSegmentationSensor::RescanActor(AActor* Actor)
{
    if (!Actor) { return; }

    // The world labels the actor first (RS ADR-0051): a new tag's class, or, for a tag taken off, the meshes' own
    // values back at once. A request, honoured while this sensor is a started reader; the world's own dispatch
    // (DispatchActorRescan) has done it already and spends it.
    if (UWorld* World = GetWorld())
    {
        if (USensorWorldSubsystem* Subsystem = World->GetSubsystem<USensorWorldSubsystem>())
        {
            Subsystem->RequestRelabelActor(Actor, this);
        }
    }

    // Reconciliation flow: check if actor currently has an RS_Seg= tag.
    // If yes → run per-actor auto-label + (instance output) RegisterInstanceActor.
    //   RegisterInstanceActor is idempotent: skips re-registration if already tracked.
    // If no but actor was previously tracked → its period closes ("untagged").
    // The gate must consider BOTH tag surfaces AutoLabelActor can label from.
    // Checking only Actor->Tags made a component-tagged actor look untagged, so
    // it never reached AutoLabelActor at all — and worse, an actor already
    // registered from the init scan hit the else-branch below and had its
    // allocations released (today that branch would close its period as
    // "untagged"). See the component-pass note in AutoLabelActor.
    const bool bHasSegTag = ActorCarriesLabelTag(Actor, USensorWorldSubsystem::ResolveLabelTagPrefix(this).TrimStartAndEnd());

    if (bHasSegTag)
    {
        // An active actor whose labels still match its registration keeps it: the world kept its numbers (RS ADR-0051).
        // One whose labels CHANGED (a retag to another class)
        // ends its period and is registered again under the new labels, the world's new numbers — the same records an
        // untag + retag write (found in review).
        // Tests: RealisticSensors.Segmentation.RescanKeepsInstanceNumber, .RetagActiveToNewClass.
        const uint32* KnownID = ActorToActorID.Find(Actor);
        const FSegActorInfo* Known = KnownID ? ActorMap.Find(*KnownID) : nullptr;
        const bool bWasActive = Known && Known->bActive;
        const bool bLabeled = AutoLabelActor(Actor);
        // Instance registration waits for init. Lifecycle dispatch reaches a sensor that is not (yet) initialised
        // (parity across control modes), and registering there would number instances from this
        // idle sensor's own counter, overwrite a tracked component's id, hand out stencils with no class
        // reservation, and write an instance_map.json outside any capture. Nothing is lost: InitializeSensor runs
        // AssignInstanceIDs, which re-registers every labelled mesh. The world applies the class label above only for a
        // started reader (RS ADR-0051).
        if (bIsInitialized && bInstancesAtStart)   // RS ADR-0052: decided at the start, whatever the live switch says
        {
            if (bWasActive && !bLabeled)
            {
                // Its tag resolves to NO class (an unknown name, a number out of range): the actor
                // is unlabeled from here, not reclassified — "reclassified" promised a new period
                // that never opened, and the sensor kept rendering the old class. It keeps its
                // actor_id; a valid retag re-opens it.
                // Test: RealisticSensors.Segmentation.InvalidRetagIsUnlabeled.
                CloseActorPeriod(Actor, TEXT("unlabeled"));
                MarkInstanceMapDirty();
            }
            else if (!(bWasActive && LabelsMatchRegistration(Actor)))
            {
                if (bWasActive)
                {
                    CloseActorPeriod(Actor, TEXT("reclassified"));
                    MarkInstanceMapDirty();
                }
                RegisterInstanceActor(Actor);
            }
        }
    }
    else if (ActorToActorID.Contains(Actor))
    {
        // Tag removed but the actor still exists and may still be moving — its last pose
        // is where we stopped watching, not where it stopped. Recorded distinctly from
        // destruction because a consumer cannot recover the difference later.
        CloseActorPeriod(Actor, TEXT("untagged"));
        MarkInstanceMapDirty();
    }
}

void USemanticSegmentationSensor::OnActorRemoved(AActor* Actor)
{
    // Destroyed: the actor is gone and its last pose is final. Unlike an untagged actor it
    // can never come back, so a later actor of the same name is a genuinely different
    // object and must not inherit this actor_id.
    // Every destroyed actor in the world lands here, tracked or not; only a tracked one
    // changes the map.
    const bool bTracked = Actor && ActorToActorID.Contains(Actor);

    CloseActorPeriod(Actor, TEXT("destroyed"));

    if (bTracked)
    {
        // Drop the mapping ONLY here. The records stay; a later actor of the same name is
        // a different object and must not inherit this actor_id.
        ActorToActorID.Remove(Actor);
        MarkInstanceMapDirty();
    }
}
