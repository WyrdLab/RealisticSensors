// USensorWorldSubsystem's labels (RS ADR-0051): the world's one data asset and one label tag prefix, the labels it
// writes from tags while a sensor reads them, and the instance numbers it writes beside them. The rest of the
// subsystem is in SensorWorldSubsystem.cpp, SensorWorldRecording.cpp, SensorWorldTrackedActors.cpp and
// SensorWorldExportNames.cpp.

#include "Control/SensorWorldSubsystem.h"
#include "Control/RsWorldLabels.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Core/LogCategories.h"
#include "Core/SensorCoreTypes.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Control/SensorCaptureDriver.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Utilities/RsActorOrder.h"
#include "Components/MeshComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"

// ============================================================================
// The world's data asset and tag prefix
// ============================================================================

USemanticPaletteAsset* USensorWorldSubsystem::GetLabelPalette() const
{
    // NOTE: const for its readers; the cache it fills is what keeps the asset loaded while the world lives: a world may
    // name a list no class references. (The segmentation and thermal class constructors still load the DEFAULT list,
    // for their colours before a start, so that one is a startup package and in every cook.)
    USensorWorldSubsystem* Self = const_cast<USensorWorldSubsystem*>(this);
    if (Self->LoadedLabelPalettePath != LabelPalette || (!LabelPalette.IsNull() && !Self->LoadedLabelPalette))
    {
        Self->LoadedLabelPalettePath = LabelPalette;
        Self->LoadedLabelPalette = LabelPalette.IsNull() ? nullptr : Cast<USemanticPaletteAsset>(LabelPalette.TryLoad());
        // Said ONCE per world and path, never per caller: every tag a walk resolves asks here (one Error per mesh
        // until 2026-11-20). The load is still tried at each ask, so a list that becomes loadable is picked up.
        // Every sensor that reads the list is refused at its start meanwhile (JudgeLabelDefinition; RS ADR-0051).
        // Test: RealisticSensors.Labels.Definition.ListThatDoesNotLoadRefusesItsReaders,
        // .ListThatLoadsLaterLetsANewSensorStart, .ListThatFailedIsAskedAgainAtALaterStart.
        if (!LabelPalette.IsNull() && !Self->LoadedLabelPalette && Self->LabelPaletteFailureSaid != LabelPalette)
        {
            Self->LabelPaletteFailureSaid = LabelPalette;
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SensorWorldSubsystem: LabelPalette '%s' does not load as a SemanticPaletteAsset. Every sensor of "
                     "this world that reads the class list (segmentation, LiDAR with semantic labels, thermal) is REFUSED "
                     "at its start while it does not load. The asset must exist at that path and, in a packaged build, "
                     "be in the cook (a directory the project always cooks, or a hard reference from cooked content); or "
                     "set LabelPalette empty for a world with no class list (a number in a tag still labels). Said once "
                     "per world and path."),
                *LabelPalette.ToString());
        }
    }
    return Self->LoadedLabelPalette;
}

bool USensorWorldSubsystem::IsLabelPaletteMissing() const
{
    return !LabelPalette.IsNull() && !GetLabelPalette();
}

bool USensorWorldSubsystem::SetLabelDefinition(USemanticPaletteAsset* Palette, const FString& TagPrefix, FString& OutRefusal)
{
    check(IsInGameThread());
    OutRefusal.Reset();
    SweepStaleLabelReaders();
    if (HasLabelReader())
    {
        OutRefusal = FString::Printf(
            TEXT("SensorWorldSubsystem: SetLabelDefinition is REFUSED: a sensor that reads labels is alive (%s), and every "
                 "such sensor of a world reads one data asset and one label tag prefix. Set them before the first one "
                 "starts, or shut those sensors down first. Nothing was changed."),
            *GetNameSafe(LabelReaders[0].Sensor.Get()));
        UE_LOG(LogRealisticSensors, Error, TEXT("%s"), *OutRefusal);
        return false;
    }
    // A sensor that is no reader but built from the asset (thermal in material mode: its class materials) would keep
    // what it built from the old one. Test: RealisticSensors.Labels.Definition.ChangeRefusedWhileAMaterialThermalLives.
    LabelDefinitionUsers.RemoveAll([](const TWeakObjectPtr<const UObject>& U) { return !U.IsValid(); });
    if (LabelDefinitionUsers.Num() > 0)
    {
        OutRefusal = FString::Printf(
            TEXT("SensorWorldSubsystem: SetLabelDefinition is REFUSED: %s built from this world's data asset and is "
                 "alive (thermal in material mode: its class materials), and would keep what it built from the old one. "
                 "Set the asset and prefix before it starts, or shut it down first. Nothing was changed."),
            *GetNameSafe(LabelDefinitionUsers[0].Get()));
        UE_LOG(LogRealisticSensors, Error, TEXT("%s"), *OutRefusal);
        return false;
    }
    if (RS::Labels::TagPrefixKey(TagPrefix).IsEmpty())
    {
        OutRefusal = FString::Printf(
            TEXT("SensorWorldSubsystem: SetLabelDefinition is REFUSED: the label tag prefix '%s' has no key (a tag is "
                 "read as <key>=<value> or <key>:<value>). Nothing was changed."), *TagPrefix);
        UE_LOG(LogRealisticSensors, Error, TEXT("%s"), *OutRefusal);
        return false;
    }
    LabelPalette = FSoftObjectPath(Palette);
    LabelTagPrefix = TagPrefix;
    NoteWorldRelabelled();
    LoadedLabelPalette = Palette;
    LoadedLabelPalettePath = LabelPalette;
    UE_LOG(LogRealisticSensors, Log, TEXT("SensorWorldSubsystem: labels use the data asset '%s' and the tag prefix '%s'"),
        *GetNameSafe(Palette), *LabelTagPrefix);
    if (UThermalWorldSubsystem* const Thermal = GetWorld() ? GetWorld()->GetSubsystem<UThermalWorldSubsystem>() : nullptr) { Thermal->ReadLabelsAgain(); }
    return true;
}

USemanticPaletteAsset* USensorWorldSubsystem::ResolveLabelPalette(const UObject* Context)
{
    const UWorld* World = Context ? Context->GetWorld() : nullptr;
    if (const USensorWorldSubsystem* Live = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr)
    {
        return Live->GetLabelPalette();
    }
    return GetDefault<USensorWorldSubsystem>()->GetLabelPalette();
}

FString USensorWorldSubsystem::ResolveLabelTagPrefix(const UObject* Context)
{
    const UWorld* World = Context ? Context->GetWorld() : nullptr;
    if (const USensorWorldSubsystem* Live = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr)
    {
        return Live->GetLabelTagPrefix();
    }
    return GetDefault<USensorWorldSubsystem>()->GetLabelTagPrefix();
}

// ============================================================================
// The readers (RS ADR-0051 decision 5)
// ============================================================================

namespace
{
    /** "'<sensor>' on '<host>'" for a log line. */
    FString DescribeLabelReader(const UObject* Sensor)
    {
        const UActorComponent* Comp = Cast<UActorComponent>(Sensor);
        const AActor* Host = Comp ? Comp->GetOwner() : nullptr;
        return FString::Printf(TEXT("'%s' on '%s'"), *GetNameSafe(Sensor), *GetNameSafe(Host));
    }

    /** Is a reader of this use a segmentation sensor (with instance output or without)? */
    bool IsSegmentationUse(ERsLabelReaderUse Use)
    {
        return Use == ERsLabelReaderUse::ClassOnly || Use == ERsLabelReaderUse::Instances;
    }

    /** The stencil values a data asset's classes rest on, and 0 (unlabelled): what thermal's private numbers skip.
     *  @param Palette  The data asset; null gives 0 only.
     *  @return The values. */
    TSet<uint8> ClassStencilsOf(const USemanticPaletteAsset* Palette)
    {
        TSet<uint8> Classes;
        Classes.Add(0);
        if (Palette)
        {
            for (const FSemanticClassEntry& Entry : Palette->Classes)
            {
                Classes.Add(Entry.ClassID);
            }
        }
        return Classes;
    }
}

bool USensorWorldSubsystem::JudgeLabelDefinition(const UObject* Sensor, const USemanticPaletteAsset* AskedPalette,
    const FString& AskedPrefix, FString& OutRefusal) const
{
    // NOTE: empty means the world's; a value equal to the world's is accepted silently (a rig that states the
    // default asset and prefix explicitly keeps working). RS ADR-0051 decision 2.
    // A class list that is named and does not load refuses every sensor that reads it, rather than let it record class
    // pictures of 0 and an empty instance map (RS ADR-0051, 2026-11-20). An EMPTY path is no list, and legal.
    // Test: RealisticSensors.Labels.Definition.ListThatDoesNotLoadRefusesItsReaders, .EmptyListRefusesNothing.
    if (IsLabelPaletteMissing())
    {
        OutRefusal = FString::Printf(
            TEXT("%s: %s is REFUSED and not initialized: it reads the world's class list, and the one this world names "
                 "(LabelPalette '%s') is not loaded. The asset must exist at that path and, in a packaged build, be in "
                 "the cook; or set LabelPalette empty for a world with no class list. Nothing was changed."),
            *GetNameSafe(Sensor ? Sensor->GetClass() : nullptr), *DescribeLabelReader(Sensor), *LabelPalette.ToString());
        return false;
    }
    const TCHAR* What = nullptr;
    FString Asked, Worlds;
    if (AskedPalette && AskedPalette != GetLabelPalette())
    {
        What = TEXT("data asset");
        Asked = AskedPalette->GetPathName();
        Worlds = LabelPalette.IsNull() ? FString(TEXT("(none)")) : LabelPalette.ToString();
    }
    else if (!AskedPrefix.TrimStartAndEnd().IsEmpty()
        && !RS::Labels::TagPrefixKey(AskedPrefix).Equals(RS::Labels::TagPrefixKey(LabelTagPrefix), ESearchCase::IgnoreCase))
    {
        What = TEXT("label tag prefix");
        Asked = AskedPrefix;
        Worlds = LabelTagPrefix;
    }
    if (!What)
    {
        return true;
    }
    OutRefusal = FString::Printf(
        TEXT("%s: %s is REFUSED and not initialized: it asks for the %s '%s' and this world's labels use '%s'. A world "
             "has one data asset and one label tag prefix, shared by every sensor that reads labels. Set them on the "
             "world: LabelPalette and LabelTagPrefix under [/Script/RealisticSensors.SensorWorldSubsystem] in "
             "DefaultGame.ini, or SetLabelDefinition before any such sensor starts; or clear this sensor's own setting "
             "(empty means the world's). Nothing was changed."),
        *GetNameSafe(Sensor ? Sensor->GetClass() : nullptr), *DescribeLabelReader(Sensor), What, *Asked, *Worlds);
    return false;
}

bool USensorWorldSubsystem::AddLabelReader(const UObject* Sensor, ERsLabelReaderUse Use, const USemanticPaletteAsset* AskedPalette,
    const FString& AskedPrefix, FString& OutRefusal)
{
    check(IsInGameThread());
    OutRefusal.Reset();
    if (!Sensor)
    {
        return true;
    }
    SweepStaleLabelReaders();
    if (IsLabelReader(Sensor))
    {
        return true;   // a started sensor's claim stays as it is
    }

    // The asset and prefix are judged before the sensor writes anything, so a refused one ends not initialized having
    // changed nothing.
    if (!JudgeLabelDefinition(Sensor, AskedPalette, AskedPrefix, OutRefusal))
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("%s"), *OutRefusal);
        return false;
    }

    LabelReaders.Add({ TWeakObjectPtr<const UObject>(Sensor), Use });
    if (!bLabelling)
    {
        // The first reader: the world labels every mesh from its tags (RS ADR-0051 decision 5).
        bLabelling = true;
        NoteWorldRelabelled();
        RelabelWorld();
    }
    else if (IsSegmentationUse(Use))
    {
        // A segmentation sensor's start labels the world from its tags again, as a segmentation sensor's start always
        // did: a host that edits tags without telling RS (code that edits AActor::Tags and calls nothing) relies on
        // it. One walk at a start, never per frame; it changes no number that is still valid (what rests is written
        // by the numbering rules). A LiDAR's or thermal's start walks nothing when a reader is alive (RS ADR-0051,
        // decision 5).
        // Test: RealisticSensors.Labels.Lifetime.SegmentationStartPicksUpChangedTags.
        // Every OTHER started segmentation reader learns what the walk changed (a class, a number minted), so no picture
        // carries a number its instance_map.json lacks (RS ADR-0051, decision 5).
        // Test: RealisticSensors.Labels.Numbers.StartRelabelReachesTheOtherSensorsMap.
        TArray<AActor*> Changed;
        RelabelWorld(&Changed);
        for (AActor* Actor : Changed)
        {
            TellLabelReaders(Actor, Sensor, /*bSkipDispatched*/ false);
        }
    }
    return true;
}

void USensorWorldSubsystem::RemoveLabelReader(const UObject* Sensor)
{
    check(IsInGameThread());
    LabelReaders.RemoveAll([Sensor](const FLabelReader& R) { return R.Sensor.Get() == Sensor; });
    SweepStaleLabelReaders();
}

void USensorWorldSubsystem::AddLabelDefinitionUser(const UObject* Sensor)
{
    check(IsInGameThread());
    if (Sensor && !LabelDefinitionUsers.ContainsByPredicate([Sensor](const TWeakObjectPtr<const UObject>& U) { return U.Get() == Sensor; }))
    {
        LabelDefinitionUsers.Add(TWeakObjectPtr<const UObject>(Sensor));
    }
}

void USensorWorldSubsystem::RemoveLabelDefinitionUser(const UObject* Sensor)
{
    check(IsInGameThread());
    LabelDefinitionUsers.RemoveAll([Sensor](const TWeakObjectPtr<const UObject>& U) { return !U.IsValid() || U.Get() == Sensor; });
}

bool USensorWorldSubsystem::IsLabelReader(const UObject* Sensor) const
{
    return Sensor && LabelReaders.ContainsByPredicate([Sensor](const FLabelReader& R) { return R.Sensor.Get() == Sensor; });
}

bool USensorWorldSubsystem::HasLabelReader() const
{
    return LabelReaders.ContainsByPredicate([](const FLabelReader& R) { return R.Sensor.IsValid(); });
}

void USensorWorldSubsystem::SweepStaleLabelReaders()
{
    // A reader destroyed without its teardown reads nothing: it is dropped, and when it was the last, the world puts
    // the originals back as at a last teardown.
    LabelReaders.RemoveAll([](const FLabelReader& R) { return !R.Sensor.IsValid(); });
    SweepInstanceReaders();
    if (bLabelling && LabelReaders.Num() == 0)
    {
        RestoreAllLabels();
    }
}

// ============================================================================
// Labelling from tags (RS ADR-0051 decisions 3, 4, 6)
// ============================================================================

int32 USensorWorldSubsystem::ResolveTagValue(const FString& Value) const
{
    // Number first, then a class name of the world's asset, ignoring case. -1: no such class.
    if (Value.IsNumeric())
    {
        const int32 Parsed = FCString::Atoi(*Value);
        if (Parsed >= 0 && Parsed <= 255)
        {
            return Parsed;
        }
    }
    // NOTE: an asset that lists one name twice resolves it to its LAST entry, as a segmentation sensor's scan of the
    // world always did (a name -> number map filled in the asset's order). The asset's own check warns of duplicate
    // numbers, not names. Test: RealisticSensors.Labels.Definition.DuplicateClassNameLastEntryWins.
    int32 Found = -1;
    if (const USemanticPaletteAsset* Palette = GetLabelPalette())
    {
        for (const FSemanticClassEntry& Entry : Palette->Classes)
        {
            if (Entry.ClassName.TrimStartAndEnd().Equals(Value, ESearchCase::IgnoreCase))
            {
                Found = static_cast<int32>(Entry.ClassID);
            }
        }
    }
    return Found;
}

int32 USensorWorldSubsystem::ResolveActorTagClass(const AActor* Actor, bool& bOutConsumed, bool bWarn) const
{
    // An actor tag labels every mesh of the actor and hides its meshes' own tags; one that resolves to no class
    // consumes the actor all the same (nothing of it is labelled). The first tag of the key decides.
    bOutConsumed = false;
    const FString Prefix = LabelTagPrefix.TrimStartAndEnd();
    for (const FName& Tag : Actor->Tags)
    {
        FString Value;
        if (!FSensorExportUtils::ParseRsTag(Tag.ToString().TrimStartAndEnd(), Prefix, Value))
        {
            continue;
        }
        bOutConsumed = true;
        const int32 Class = ResolveTagValue(Value);
        if (Class < 0 && bWarn)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("AutoLabel: '%s' on actor '%s' is not a valid integer or class name"), *Value, *Actor->GetName());
        }
        return Class;
    }
    return -1;
}

int32 USensorWorldSubsystem::ResolveMeshTagClass(const UMeshComponent* Mesh, bool& bOutInvalid, bool bWarn, FString* OutValue) const
{
    bOutInvalid = false;
    const FString Prefix = LabelTagPrefix.TrimStartAndEnd();
    for (const FName& Tag : Mesh->ComponentTags)
    {
        FString Value;
        if (!FSensorExportUtils::ParseRsTag(Tag.ToString().TrimStartAndEnd(), Prefix, Value))
        {
            continue;
        }
        const int32 Class = ResolveTagValue(Value);
        if (Class < 0)
        {
            bOutInvalid = true;
            if (OutValue)
            {
                *OutValue = Value;
            }
            if (bWarn)
            {
                // FIXME: a PARTLY invalid component retag of a labelled actor is only this warning. The mesh keeps the
                // label it had, and a segmentation sensor's instance records no event; a whole-actor invalid retag, or
                // one where no component tag of the actor labels any more, unlabels the actor. The proper version
                // unlabels this one mesh (a segmentation sensor closes its instance).
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("AutoLabel: '%s' on component '%s' (actor '%s') is not a valid integer or class name — "
                         "the component is not relabeled: it keeps any label it already had, and no instance "
                         "event is recorded for it"),
                    *Value, *Mesh->GetName(), *GetNameSafe(Mesh->GetOwner()));
            }
        }
        return Class;
    }
    return -1;
}

ERsPartLeft USensorWorldSubsystem::LabelLostReason(const AActor& Actor, const UMeshComponent* Mesh) const
{
    // The instance map's words for an actor whose label went (USemanticSegmentationSensor's rescan: "untagged" when no
    // label tag key is left, "unlabeled" when one is left that resolves to no class), read per mesh: the actor's tags
    // label every mesh, else the mesh's own.
    const FString Prefix = LabelTagPrefix.TrimStartAndEnd();
    const auto CarriesKey = [&Prefix](const TArray<FName>& Tags)
    {
        return Tags.ContainsByPredicate([&Prefix](const FName& Tag) { return FSensorExportUtils::IsRsTagKey(Tag.ToString(), Prefix); });
    };
    return CarriesKey(Actor.Tags) || (Mesh && CarriesKey(Mesh->ComponentTags)) ? ERsPartLeft::Unlabeled : ERsPartLeft::Untagged;
}

int32 USensorWorldSubsystem::ResolveTagClass(const AActor* Actor, const UMeshComponent* Mesh) const
{
    if (!Actor)
    {
        return 0;
    }
    bool bConsumed = false;
    const int32 ActorClass = ResolveActorTagClass(Actor, bConsumed, /*bWarn*/ false);
    if (bConsumed)
    {
        return FMath::Max(ActorClass, 0);
    }
    if (!Mesh)
    {
        return 0;
    }
    bool bInvalid = false;
    return FMath::Max(ResolveMeshTagClass(Mesh, bInvalid, /*bWarn*/ false), 0);
}

FRsMeshLabel& USensorWorldSubsystem::TouchMeshLabel(UMeshComponent* Mesh)
{
    check(IsInGameThread());
    check(!bStencilsLent);   // it reads the live stencil as the mesh's own (RS ADR-0052)
    // The originals are read ONCE, the first time the world touches the mesh: what the last reader's leave puts back.
    if (FRsMeshLabel* Found = MeshLabels.Find(FObjectKey(Mesh)))
    {
        return *Found;
    }
    FRsMeshLabel& Rec = MeshLabels.Add(FObjectKey(Mesh));
    Rec.Mesh = Mesh;
    Rec.Owner = Mesh->GetOwner();
    Rec.OriginalStencil = Mesh->CustomDepthStencilValue;
    Rec.bOriginalRenderCustomDepth = Mesh->bRenderCustomDepth;
    return Rec;
}

void USensorWorldSubsystem::RelabelActorMeshes(AActor* Actor, FHandStencilled& Hand)
{
    check(IsInGameThread());
    check(!bStencilsLent);   // it reads live stencils and writes resting ones (RS ADR-0052)
    bool bConsumed = false;
    const int32 ActorClass = ResolveActorTagClass(Actor, bConsumed, /*bWarn*/ true);

    TArray<UMeshComponent*> Meshes;
    Actor->GetComponents<UMeshComponent>(Meshes);
    // An invalid component tag keeps the label its mesh had only while another component tag of the actor still labels
    // (the FIXME at ResolveMeshTagClass). When none does, the actor is unlabelled: each mesh gets its own values back,
    // as an invalid actor tag does (and as a segmentation sensor's own labelling made it, before the world labelled).
    // Test: RealisticSensors.Labels.Lifetime.WhollyInvalidComponentRetagUnlabels.
    bool bAnyComponentLabels = false;
    if (!bConsumed)
    {
        for (const UMeshComponent* Mesh : Meshes)
        {
            bool bInvalid = false;
            bAnyComponentLabels |= Mesh && ResolveMeshTagClass(Mesh, bInvalid, /*bWarn*/ false) >= 0;
        }
    }
    for (UMeshComponent* Mesh : Meshes)
    {
        if (!Mesh)
        {
            continue;
        }
        int32 Class = -1;
        int32 PartClass = -1;
        bool bKeep = false;
        if (bConsumed)
        {
            Class = ActorClass;
            if (ActorClass >= 0)
            {
                // A part's own tag is read under an actor tag too (RS ADR-0052, the plan's defect 10): the record names
                // the part's class; what the mesh shows (its stencil, the class picture) stays the actor's class. An own
                // tag that names no class gives the actor's, with one Warning.
                bool bPartInvalid = false;
                FString PartValue;
                PartClass = ResolveMeshTagClass(Mesh, bPartInvalid, /*bWarn*/ false, &PartValue);
                if (bPartInvalid)
                {
                    UE_LOG(LogRealisticSensors, Warning,
                        TEXT("AutoLabel: '%s' on component '%s' (actor '%s', whose own tag gives class %d) is not a valid "
                             "integer or class name: the part takes its actor's class"),
                        *PartValue, *Mesh->GetName(), *Actor->GetName(), ActorClass);
                }
                PartClass = PartClass >= 0 ? PartClass : ActorClass;
            }
        }
        else
        {
            bool bInvalid = false;
            Class = ResolveMeshTagClass(Mesh, bInvalid, /*bWarn*/ true);
            PartClass = Class;
            bKeep = bInvalid && bAnyComponentLabels;   // the FIXME at ResolveMeshTagClass: it keeps the label it had
        }
        FRsMeshLabel* Existing = MeshLabels.Find(FObjectKey(Mesh));
        if (bKeep && Existing && Existing->bTagged)
        {
            continue;
        }

        if (Class >= 0)
        {
            FRsMeshLabel& Rec = TouchMeshLabel(Mesh);
            const uint8 OwnerClass = bConsumed ? static_cast<uint8>(ActorClass) : 0;
            if (!Rec.bTagged || Rec.ClassID != Class || Rec.PartClassID != PartClass
                || Rec.bOwnerTagged != bConsumed || Rec.OwnerClassID != OwnerClass)
            {
                NoteActorRelabelled(*Actor);
            }
            Rec.ClassID = static_cast<uint8>(Class);
            Rec.PartClassID = static_cast<uint8>(PartClass);
            Rec.bOwnerTagged = bConsumed;
            Rec.OwnerClassID = OwnerClass;
            Rec.bTagged = true;
            Rec.bSwitchedOff = false;
            WriteRestingLabel(Rec);
            continue;
        }

        // No class from any tag. A mesh that had one gets its originals back at once (RS ADR-0051 decision 6).
        const bool bWasTagged = Existing && Existing->bTagged;
        if (bWasTagged)
        {
            Existing->ClassID = 0;
            Existing->PartClassID = 0;
            Existing->bOwnerTagged = false;
            Existing->OwnerClassID = 0;
            Existing->bTagged = false;
            NoteActorRelabelled(*Actor);
        }
        // A stencil typed by hand is not a label (decision 3): its custom depth goes off while a reader lives. Judged on
        // what the mesh shows without the world's writes: its originals when the world touched it (a private number is
        // the world's too), else what it shows now.
        const int32 Shown = bWasTagged ? Existing->OriginalStencil : Mesh->CustomDepthStencilValue;
        const bool bShownOn = bWasTagged ? Existing->bOriginalRenderCustomDepth : Mesh->bRenderCustomDepth;
        if ((bWasTagged || !Existing) && bShownOn && Shown > 0)
        {
            FRsMeshLabel& Rec = TouchMeshLabel(Mesh);
            Rec.bSwitchedOff = true;
            if (Hand.Count++ == 0)
            {
                Hand.FirstMesh = Mesh->GetName();
                Hand.FirstActor = Actor->GetName();
                Hand.FirstStencil = Shown;
            }
        }
        if (FRsMeshLabel* Rec = MeshLabels.Find(FObjectKey(Mesh)))
        {
            WriteRestingLabel(*Rec);
        }
    }

    // RS ADR-0052 (the owner's answer to the stage 2 design, question 3): the hand-stencil rule reaches every primitive
    // the walk meets, not only meshes. A landscape's surface, a particle system or a text component that shows a stencil
    // typed by hand would otherwise be read as an instance number by a capture with instances, while a class-only
    // capture showed it as a class. Labels are set on mesh components only, so such a primitive is no label: its custom
    // depth goes off while a reader lives (out of the class pictures and stencil-mode thermal too), its stencil
    // untouched, and the last reader's leave switches it on again. A landscape component honours its own switch. A BSP
    // brush is NOT met: its surface is a model component the level owns, in no actor's component list (ADR-0052, "What
    // would make it wrong"). One its host switched on again is switched off again at every walk that meets it, as a
    // mesh is (WriteRestingLabel), and not counted again.
    // Tests: RealisticSensors.Labels.HandStencilled.NonMeshPrimitiveIsSwitchedOff,
    // .NonMeshPrimitiveSwitchedOnAgainIsSwitchedOffAtTheNextWalk.
    TArray<UPrimitiveComponent*> Primitives;
    Actor->GetComponents<UPrimitiveComponent>(Primitives);
    for (UPrimitiveComponent* Primitive : Primitives)
    {
        if (!Primitive || Primitive->IsA<UMeshComponent>() || !Primitive->bRenderCustomDepth)
        {
            continue;
        }
        if (SwitchedOffPrimitives.Contains(FObjectKey(Primitive)))
        {
            Primitive->SetRenderCustomDepth(false);   // its host switched it on again
            continue;
        }
        if (Primitive->CustomDepthStencilValue <= 0)
        {
            continue;
        }
        SwitchedOffPrimitives.Add(FObjectKey(Primitive), Primitive);
        Primitive->SetRenderCustomDepth(false);
        if (Hand.Count++ == 0)
        {
            Hand.FirstMesh = Primitive->GetName();
            Hand.FirstActor = Actor->GetName();
            Hand.FirstStencil = Primitive->CustomDepthStencilValue;
        }
    }
}

void USensorWorldSubsystem::RestingOf(const FRsMeshLabel& Rec, bool& bOutOn, int32& OutStencil) const
{
    // What rests in a mesh's stencil, in this order (RS ADR-0051): thermal's private number while a thermal sensor holds
    // one; else its class while a tag gives one; else its own values (custom depth off for a stencil typed by hand). No
    // instance number rests there: the world lends them inside an instance reader's capture (RS ADR-0052).
    bOutOn = Rec.bOriginalRenderCustomDepth;
    OutStencil = Rec.OriginalStencil;
    if (Rec.PrivateStencil != 0)
    {
        bOutOn = true;
        OutStencil = Rec.PrivateStencil;
    }
    else if (Rec.bTagged)
    {
        bOutOn = true;
        OutStencil = Rec.ClassID;
    }
    else if (Rec.bSwitchedOff)
    {
        bOutOn = false;
    }
}

void USensorWorldSubsystem::WriteRestingLabel(const FRsMeshLabel& Rec)
{
    check(IsInGameThread());
    check(!bStencilsLent);   // a loan's return writes the resting values (RS ADR-0052)
    UMeshComponent* Mesh = Rec.Mesh.Get();
    if (!Mesh)
    {
        return;
    }
    bool bOn = false;
    int32 Stencil = 0;
    RestingOf(Rec, bOn, Stencil);
    Mesh->SetRenderCustomDepth(bOn);
    Mesh->SetCustomDepthStencilValue(Stencil);
}

void USensorWorldSubsystem::SayHandStencilled(const FHandStencilled& Hand, ELogVerbosity::Type Verbosity) const
{
    if (Hand.Count == 0)
    {
        return;
    }
    const FString Line = FString::Printf(
        TEXT("SensorWorldSubsystem: %d component(s) show a custom depth stencil that is not an RS label (first: '%s' on "
             "actor '%s', stencil %d). Their custom depth is switched off while a sensor that reads labels is alive, and "
             "put back when the last one leaves. A mesh is labelled by a %s tag on its actor or on itself; a component "
             "that is not a mesh cannot be labelled."),
        Hand.Count, *Hand.FirstMesh, *Hand.FirstActor, Hand.FirstStencil, *RS::Labels::TagPrefixKey(LabelTagPrefix));
    if (Verbosity == ELogVerbosity::Warning)
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("%s"), *Line);
    }
    else
    {
        UE_LOG(LogRealisticSensors, Log, TEXT("%s"), *Line);
    }
}

void USensorWorldSubsystem::RelabelWorld(TArray<AActor*>* OutChanged)
{
    check(IsInGameThread());
    check(!bStencilsLent);   // RS ADR-0052
    UWorld* World = GetWorld();
    if (!World || !bLabelling)
    {
        return;
    }
    // Records of meshes that are gone (a streamed-out level raises no destroy event) are swept here.
    for (auto It = MeshLabels.CreateIterator(); It; ++It)
    {
        if (!It.Value().Mesh.IsValid())
        {
            It.RemoveCurrent();
        }
    }
    for (auto It = SwitchedOffPrimitives.CreateIterator(); It; ++It)
    {
        if (!It.Value().IsValid())
        {
            It.RemoveCurrent();
        }
    }
    FHandStencilled Hand;
    int32 Labelled = 0;
    // An actor whose walk moved the generation changed a class or a number (every such change moves it).
    const auto Walk = [this, OutChanged](AActor* Actor, TFunctionRef<void(AActor*)> Fn)
    {
        const uint32 Before = LabelGeneration;
        Fn(Actor);
        if (OutChanged && LabelGeneration != Before)
        {
            OutChanged->AddUnique(Actor);
        }
    };
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        Walk(*It, [this, &Hand](AActor* A) { RelabelActorMeshes(A, Hand); });
    }
    if (bNumbering)
    {
        // The instance numbers follow the labels, in name order (a mesh new to the numbering takes the next number).
        for (AActor* Actor : FRsActorOrder::SortedActors(World))
        {
            Walk(Actor, [this](AActor* A) { NumberActorInstances(A, ERsPartLeft::Reclassified); });
        }
        SayPastTheLimit();
    }
    for (const TPair<FObjectKey, FRsMeshLabel>& Pair : MeshLabels)
    {
        Labelled += Pair.Value.bTagged ? 1 : 0;
    }
    SayHandStencilled(Hand, ELogVerbosity::Warning);
    if (UThermalWorldSubsystem* const Thermal = World->GetSubsystem<UThermalWorldSubsystem>()) { Thermal->ReadLabelsAgain(); }   // RS ADR-0064
    UE_LOG(LogRealisticSensors, Log, TEXT("SensorWorldSubsystem: labelled %d mesh(es) from tags of the prefix '%s'"),
        Labelled, *LabelTagPrefix);
}

void USensorWorldSubsystem::TellLabelReaders(AActor* Actor, const UObject* Except, bool bSkipDispatched, bool bDestroyed)
{
    check(IsInGameThread());
    if (!Actor)
    {
        return;
    }
    // Segmentation alone keeps label records of its own (its instance records and map); LiDAR and thermal read the
    // world's. A copy: a sensor's rescan may start or stop another.
    const TArray<FLabelReader> Readers = LabelReaders;
    for (const FLabelReader& R : Readers)
    {
        UObject* Object = const_cast<UObject*>(R.Sensor.Get());
        ISensorInterface* Sensor = Object ? Cast<ISensorInterface>(Object) : nullptr;
        if (!Sensor || Object == Except || !IsSegmentationUse(R.Use))
        {
            continue;
        }
        if (bSkipDispatched && Sensor->GetCommonSettings().RescanPolicy == ERescanPolicy::Subsystem
            && WorldSensors.ContainsByPredicate([Object](const TWeakInterfacePtr<ISensorInterface>& W) { return W.GetObject() == Object; }))
        {
            continue;   // the dispatch told it
        }
        if (bDestroyed)
        {
            Sensor->OnActorRemoved(Actor);
            continue;
        }
        TGuardValue<AActor*> Dispatching(DispatchingActor, Actor);   // the world has labelled the actor: its request is spent
        Sensor->RescanActor(Actor);
    }
}

void USensorWorldSubsystem::RelabelActor(AActor* Actor)
{
    check(IsInGameThread());
    if (!Actor)
    {
        return;
    }
    if (!bLabelling)
    {
        // NOTE: no reader lives, so nothing is labelled; RS was told of a change on the actor all the same, and a sensor
        // that reads tags without being a reader (thermal in material mode) keeps classes it reads again when the
        // generation moves, told of the edit or not. Test: RealisticSensors.Labels.Readers.ThermalMaterialClassFollowsATagEdit.
        NoteActorRelabelled(*Actor);
        return;
    }
    FHandStencilled Hand;
    RelabelActorMeshes(Actor, Hand);
    SayHandStencilled(Hand, ELogVerbosity::Log);   // a per-actor rescan says it at Log level (the design's choice 7)
    if (bNumbering)
    {
        NumberActorInstances(Actor, ERsPartLeft::Reclassified);
        SayPastTheLimit();
    }
}

void USensorWorldSubsystem::ForgetActorLabels(AActor* Actor)
{
    check(IsInGameThread());
    if (!Actor)
    {
        return;
    }
    // No mesh write: the actor is going. Its tracked components go with it (a segmentation sensor's OnActorRemoved
    // dropped them until the world numbered instances), and so do its numbers: a private number no thermal sensor gave
    // back (one not told of the destruction) and its instance numbers. The tables are built again (the generation).
    // The actor's own meshes only, not a walk of every record per destroyed actor (the actor is still whole here, at its
    // OnDestroyed). A record whose mesh went some other way is swept at the next RelabelWorld.
    UnregisterTrackedComponents(Actor);
    bool bForgot = ActorLabels.Remove(FObjectKey(Actor)) > 0;
    TArray<UMeshComponent*> Meshes;
    Actor->GetComponents<UMeshComponent>(Meshes);
    for (const UMeshComponent* Mesh : Meshes)
    {
        bForgot |= Mesh && MeshLabels.Remove(FObjectKey(Mesh)) > 0;
    }
    TArray<UPrimitiveComponent*> Primitives;
    Actor->GetComponents<UPrimitiveComponent>(Primitives);
    for (const UPrimitiveComponent* Primitive : Primitives)
    {
        SwitchedOffPrimitives.Remove(FObjectKey(Primitive));
    }
    if (bForgot) { NoteActorRelabelled(*Actor); }
}

void USensorWorldSubsystem::RestoreAllLabels()
{
    check(IsInGameThread());
    check(!bStencilsLent);   // RS ADR-0052
    if (bNumbering)
    {
        StopNumbering();
    }
    for (const TPair<FObjectKey, FRsMeshLabel>& Pair : MeshLabels)
    {
        if (UMeshComponent* Mesh = Pair.Value.Mesh.Get())
        {
            Mesh->SetCustomDepthStencilValue(Pair.Value.OriginalStencil);
            Mesh->SetRenderCustomDepth(Pair.Value.bOriginalRenderCustomDepth);
        }
    }
    for (const TPair<FObjectKey, TWeakObjectPtr<UPrimitiveComponent>>& Pair : SwitchedOffPrimitives)
    {
        if (UPrimitiveComponent* Primitive = Pair.Value.Get())
        {
            Primitive->SetRenderCustomDepth(true);   // only one that showed custom depth was switched off
        }
    }
    UE_LOG(LogRealisticSensors, Log,
        TEXT("SensorWorldSubsystem: the last sensor that reads labels left: %d mesh(es) and %d other component(s) have "
             "their own stencil and custom depth switch back"), MeshLabels.Num(), SwitchedOffPrimitives.Num());
    MeshLabels.Empty();
    SwitchedOffPrimitives.Empty();
    bLabelling = false;
    NoteWorldRelabelled();
}

void USensorWorldSubsystem::NoteActorRelabelled(const AActor& Actor)
{
    ++LabelGeneration;
    const TObjectKey<AActor> Key(&Actor);
    if (Relabelled.Num() > 0 && Relabelled.Last().Value == Key)   // its next mesh
    {
        Relabelled.Last().Key = LabelGeneration;
        return;
    }
    if (Relabelled.Num() >= MaxRelabelled)
    {
        // The older half goes: whoever has not looked since then reads every label again.
        RelabelledFrom = Relabelled[MaxRelabelled / 2 - 1].Key;
        Relabelled.RemoveAt(0, MaxRelabelled / 2);
    }
    Relabelled.Emplace(LabelGeneration, Key);
}

void USensorWorldSubsystem::NoteWorldRelabelled()
{
    ++LabelGeneration;
    Relabelled.Reset();
    RelabelledFrom = LabelGeneration;
}

bool USensorWorldSubsystem::FindRelabelledSince(const uint32 Generation, TSet<TObjectKey<AActor>>& OutActors) const
{
    if (Generation < RelabelledFrom) { return false; }
    for (int32 i = Relabelled.Num() - 1; i >= 0 && Relabelled[i].Key > Generation; --i) { OutActors.Add(Relabelled[i].Value); }
    return true;
}

void USensorWorldSubsystem::RequestRelabelWorld(const UObject* Requester)
{
    check(IsInGameThread());
    if (!IsLabelReader(Requester))
    {
        UE_LOG(LogRealisticSensors, Verbose,
            TEXT("SensorWorldSubsystem: %s asked the world to label and is not a started sensor that reads labels: "
                 "nothing labelled"), *DescribeLabelReader(Requester));
        return;
    }
    if (!bRescanningAllSensors)
    {
        RelabelWorld();
    }
}

void USensorWorldSubsystem::RequestRelabelActor(AActor* Actor, const UObject* Requester)
{
    check(IsInGameThread());
    if (Actor && Actor != DispatchingActor && IsLabelReader(Requester))
    {
        RelabelActor(Actor);
    }
}

// ============================================================================
// Reads
// ============================================================================

const FRsMeshLabel* USensorWorldSubsystem::FindMeshLabel(const UMeshComponent* Mesh) const
{
    return Mesh ? MeshLabels.Find(FObjectKey(Mesh)) : nullptr;
}

uint8 USensorWorldSubsystem::ClassOfMesh(const UMeshComponent* Mesh) const
{
    const FRsMeshLabel* Rec = FindMeshLabel(Mesh);
    return Rec && Rec->bTagged ? Rec->ClassID : 0;
}

uint8 USensorWorldSubsystem::ClassOfMeshNow(const UMeshComponent* Mesh) const
{
    if (!Mesh) { return 0; }
    return FindMeshLabel(Mesh) ? ClassOfMesh(Mesh) : static_cast<uint8>(ResolveTagClass(Mesh->GetOwner(), Mesh));
}

uint8 USensorWorldSubsystem::PartClassOf(const UMeshComponent* Mesh) const
{
    const FRsMeshLabel* Rec = FindMeshLabel(Mesh);
    return Rec && Rec->bTagged ? Rec->PartClassID : 0;
}

bool USensorWorldSubsystem::OwnerClassOf(const UMeshComponent* Mesh, uint8& OutClassID) const
{
    const FRsMeshLabel* Rec = FindMeshLabel(Mesh);
    if (!Rec || !Rec->bTagged || !Rec->bOwnerTagged)
    {
        return false;
    }
    OutClassID = Rec->OwnerClassID;
    return true;
}

const FRsLabelTables& USensorWorldSubsystem::GetLabelTables() const
{
    // Built from the records when the generation moved (every change of a class or of a number that is not one moves
    // it), so a capture copies, never walks. The only values the world hands out at rest are thermal's private numbers.
    // Tests: RealisticSensors.Labels.Tables.PrivateNumberReadsItsClass, .ClassNumberIsItself.
    if (LabelTablesGeneration != LabelGeneration)
    {
        for (int32 Stencil = 0; Stencil < 256; ++Stencil)
        {
            LabelTables.ClassOfStencil[Stencil] = static_cast<uint8>(Stencil);
        }
        for (FObjectKey& Owner : LabelTables.OwnerOfStencil)
        {
            Owner = FObjectKey();
        }
        for (const TPair<FObjectKey, FRsMeshLabel>& Pair : MeshLabels)
        {
            if (Pair.Value.PrivateStencil != 0)
            {
                LabelTables.ClassOfStencil[Pair.Value.PrivateStencil] = Pair.Value.bTagged ? Pair.Value.ClassID : 0;
                LabelTables.OwnerOfStencil[Pair.Value.PrivateStencil] = FObjectKey(Pair.Value.Owner.Get());
            }
        }
        LabelTablesGeneration = LabelGeneration;
    }
    return LabelTables;
}

void USensorWorldSubsystem::TagLabelledMeshes(const AActor* Actor, TArray<UMeshComponent*>& Out) const
{
    if (!Actor)
    {
        return;
    }
    TArray<UMeshComponent*> Meshes;
    Actor->GetComponents<UMeshComponent>(Meshes);
    for (UMeshComponent* Mesh : Meshes)
    {
        const FRsMeshLabel* Rec = FindMeshLabel(Mesh);
        if (Rec && Rec->bTagged)
        {
            Out.Add(Mesh);
        }
    }
}

void USensorWorldSubsystem::CollectLabelledClasses(TArray<TPair<uint8, const AActor*>>& Out) const
{
    for (const TPair<FObjectKey, FRsMeshLabel>& Pair : MeshLabels)
    {
        const FRsMeshLabel& Rec = Pair.Value;
        if (Rec.bTagged && Rec.Mesh.IsValid()
            && !Out.ContainsByPredicate([&Rec](const TPair<uint8, const AActor*>& P) { return P.Key == Rec.ClassID; }))
        {
            Out.Add({ Rec.ClassID, Rec.Owner.Get() });
        }
    }
}


// ============================================================================
// Instance numbers (RS ADR-0051): one per labelled mesh
// ============================================================================

bool USensorWorldSubsystem::NumberInstances(const UObject* Reader)
{
    check(IsInGameThread());
    if (!IsLabelReader(Reader))
    {
        return false;
    }
    SweepInstanceReaders();
    const bool bAskedBefore = InstanceReaders.ContainsByPredicate(
        [Reader](const TWeakObjectPtr<const UObject>& R) { return R.Get() == Reader; });
    if (!bAskedBefore)
    {
        InstanceReaders.Add(TWeakObjectPtr<const UObject>(Reader));
    }
    if (!bNumbering)
    {
        // The first instance reader: the world numbers every labelled mesh. RS ADR-0052: the setting is read when a
        // numbering begins: here, and at a quiet session start (NumberInstancesAgainAtSessionStart), nowhere else.
        bTwoDraws = bStartInstancesInTwoDraws;
        bNumbering = true;
        RenumberInstances();
    }
    else if (bAskedBefore && !bRescanningAllSensors)
    {
        // A sensor's own rescan restarts the numbering, as one sensor did alone (the TODO(scope) at AssignInstanceIDs);
        // beside another sensor that reads them the numbers are kept, so both go on reading the same ones.
        if (InstanceReaders.Num() == 1)
        {
            RenumberInstances();
        }
        else
        {
            UE_LOG(LogRealisticSensors, Log,
                TEXT("SensorWorldSubsystem: %s rescans and keeps the world's instance numbers: %d other sensor(s) read "
                     "them (rescan_world numbers them again from 1 for every sensor)"),
                *DescribeLabelReader(Reader), InstanceReaders.Num() - 1);
        }
    }
    return true;
}

uint32 USensorWorldSubsystem::ActorIDOf(AActor* Actor)
{
    check(IsInGameThread());
    if (!Actor || !bNumbering)
    {
        return 0;
    }
    // Handed out when first asked, not when numbered: one sensor's ids are then the ones it numbered by itself (its
    // registrations in name order from 1, a later actor next), and a second sensor reads them.
    // Test: RealisticSensors.Labels.Numbers.TwoSensorsExportTheSameActorIds.
    FRsActorLabel& Rec = ActorLabels.FindOrAdd(FObjectKey(Actor));
    Rec.Actor = Actor;
    if (Rec.ActorID == 0)
    {
        Rec.ActorID = NextActorID++;
    }
    return Rec.ActorID;
}

void USensorWorldSubsystem::MarkActorTracked(AActor* Actor)
{
    check(IsInGameThread());
    static const FName TrackTag(TEXT("RS_Track"));
    if (Actor && !Actor->ActorHasTag(TrackTag))
    {
        Actor->Tags.Add(TrackTag);
    }
}

uint32 USensorWorldSubsystem::InstanceIDOfMesh(const UMeshComponent* Mesh) const
{
    const FRsMeshLabel* Rec = FindMeshLabel(Mesh);
    return Rec && Rec->bTagged && Rec->ClassID > 0 ? Rec->InstanceID : 0;
}

void USensorWorldSubsystem::RebaseInstanceNumbers(const UObject* Reader)
{
    check(IsInGameThread());
    if (!bNumbering || !InstanceReaders.ContainsByPredicate(
            [Reader](const TWeakObjectPtr<const UObject>& R) { return R.Get() == Reader; }))
    {
        return;
    }
    // An actor another instance reader still holds a record of (a sensor of another owner whose session runs on, which
    // reopens it at a retag under the id it holds) keeps its numbers, so a retag gives every sensor that id; one no
    // other reader holds is forgotten, as this sensor drops its record (RS ADR-0051).
    // Test: RealisticSensors.Labels.Numbers.TwoSessionStartsNameAnActorByOneId.
    // DEBT: an IDLE reader counts too: a sensor whose records closed with its session and that never starts another keeps
    // the actors it recorded, and so their ids, for every other sensor until its own next session start or its shutdown.
    // The proper version counts only a reader whose records are open (AreInstanceRecordsOpen) and has an idle reader
    // rebase its records when it opens them again.
    TSet<const AActor*> HeldByOthers;
    for (const TWeakObjectPtr<const UObject>& Other : InstanceReaders)
    {
        const USemanticSegmentationSensor* Seg = Cast<USemanticSegmentationSensor>(Other.Get());
        if (Seg && Seg != Reader)
        {
            TArray<AActor*> Held;
            Seg->GetRecordedActors(Held);
            HeldByOthers.Append(Held);
        }
    }
    for (auto It = ActorLabels.CreateIterator(); It; ++It)
    {
        FRsActorLabel& Rec = It.Value();
        AActor* Actor = Rec.Actor.Get();
        if (!Actor || (!Rec.bNumbered && !HeldByOthers.Contains(Actor)))
        {
            It.RemoveCurrent();
            continue;
        }
        // One pass over the meshes, one over the numbers: the names are FNames, no string made per compare.
        TArray<UMeshComponent*> Meshes;
        Actor->GetComponents<UMeshComponent>(Meshes);
        TSet<FName> Names;
        Names.Reserve(Meshes.Num());
        for (const UMeshComponent* M : Meshes)
        {
            if (M) { Names.Add(M->GetFName()); }
        }
        for (auto Given = Rec.GivenIDs.CreateIterator(); Given; ++Given)
        {
            if (!Names.Contains(Given.Key().Get<0>()))
            {
                Given.RemoveCurrent();
            }
        }
    }
}

bool USensorWorldSubsystem::NumberInstancesAgainAtSessionStart(const FString& Starter,
    TFunctionRef<bool(const UObject*)> TakenInByThisStart)
{
    check(IsInGameThread());
    SweepInstanceReaders();
    if (!bNumbering)
    {
        return false;   // no instance reader: nothing is numbered, and the first one numbers from 1 at its start
    }
    // RS ADR-0052 decision 12 (the owner's answer to the stage 2 design, question 12): numbers are handed out, never
    // reused, so a host that spawns and destroys labelled actors would reach two draws, and in a long run the limit, in
    // a world that never held that many. A quiet start is the one point where no frame or map can still name an old
    // number: a session's end lands its own tail before the session leaves the ledger.
    // Every reason that holds is named, with the first sensor it holds for: the last two last until that sensor captures
    // again (a hand-driven sensor's frame left in its queue), or shuts down (its records open), which a host may never
    // do, so the line says which.
    TArray<FString> KeptBecause;
    if (NameLedger->HasRunningSession())
    {
        KeptBecause.Add(TEXT("another session runs in this world"));
    }
    TArray<USemanticSegmentationSensor*> Readers;
    const USemanticSegmentationSensor* InFlight = nullptr;
    USemanticSegmentationSensor* OpenRecords = nullptr;
    USemanticSegmentationSensor* OpenInSession = nullptr;
    USemanticSegmentationSensor* OpenTakenIn = nullptr;
    for (const TWeakObjectPtr<const UObject>& R : InstanceReaders)
    {
        // NOTE: the list holds its readers const (the world reads them); a reader's frames are asked of and its records
        // rebuilt by the sensor itself.
        USemanticSegmentationSensor* Seg = Cast<USemanticSegmentationSensor>(const_cast<UObject*>(R.Get()));
        if (!Seg)
        {
            continue;
        }
        Readers.Add(Seg);
        // A frame in flight was drawn with the old numbers and would be decoded against records that name new ones.
        // Test: RealisticSensors.Labels.Numbers.SessionStartWithAFrameInFlightKeepsNumbers.
        if (!InFlight && Seg->HoldsUndeliveredFrame())
        {
            InFlight = Seg;
        }
        // A sensor whose records are open writes its folder's map as its numbers change. Outside any running session
        // (a sensor in Manual control mode, or one started by hand) the map there names the numbers its frames were
        // drawn with, for as long as it stays started. Inside a running session of another owner it keeps the numbers
        // too (that session's frames carry them), and "another session runs" is said as well; it is named apart, as
        // what it is. One the STARTING session takes in (a World or Group sensor started before its owner's first
        // session) keeps them for this session only: its records close when this session ends. Each keeps the numbers
        // as before; only the words and the level differ.
        // Tests: RealisticSensors.Labels.Numbers.SessionStartBesideAHandDrivenReaderKeepsNumbers,
        // .SessionStartBesideALiveSessionKeepsNumbers, .ReaderStartedBeforeItsOwnersSessionKeepsNumbersOnce.
        if (Seg->AreInstanceRecordsOpen())
        {
            const FSensorCaptureDriver* Holder = FSensorInterfaceUtils::FindCaptureDriver(Seg);
            const bool bInRunningSession = Holder && Holder->IsSessionActive()
                && Holder->IsSessionSensor(TScriptInterface<ISensorInterface>(Seg));
            USemanticSegmentationSensor*& Slot = bInRunningSession ? OpenInSession
                : TakenInByThisStart(Seg) ? OpenTakenIn : OpenRecords;
            Slot = Slot ? Slot : Seg;
        }
    }
    if (InFlight)
    {
        KeptBecause.Add(FString::Printf(TEXT("'%s' holds a frame captured and not yet delivered (until that sensor "
            "captures again or its session ends)"), *InFlight->GetSensorName()));
    }
    if (OpenRecords)
    {
        KeptBecause.Add(FString::Printf(TEXT("'%s' writes its instance map outside a session (until that sensor shuts "
            "down)"), *OpenRecords->GetSensorName()));
    }
    if (OpenInSession)
    {
        KeptBecause.Add(FString::Printf(TEXT("'%s' writes its instance map in a running session (until that session "
            "ends)"), *OpenInSession->GetSensorName()));
    }
    if (OpenTakenIn)
    {
        KeptBecause.Add(FString::Printf(TEXT("'%s' was started before this session, which takes it in (until this "
            "session ends)"), *OpenTakenIn->GetSensorName()));
    }
    if (KeptBecause.Num() > 0)
    {
        const FString Kept = FString::Printf(TEXT("%s: a session starts and the world keeps its instance numbers (%u handed "
            "out, %d draw(s)): %s"), *Starter, NextInstanceID - 1, InstanceDraws(), *FString::Join(KeptBecause, TEXT("; ")));
        if (OpenRecords)
        {
            // The one reason that can last for good (RS ADR-0052, decision 12's lines of 2026-11-19): a sensor started
            // outside any recording (in Manual control mode, or by hand) that no running or starting session takes in
            // keeps the numbers for every recording in this world while it stays started, so its line is a Warning, once
            // per start. The other reasons end by themselves and stay Log lines.
            // Test: RealisticSensors.Labels.Numbers.SessionStartBesideAHandDrivenReaderKeepsNumbers.
            const UEnum* Modes = StaticEnum<ESensorControlMode>();
            const FString Mode = Modes
                ? Modes->GetNameStringByValue(static_cast<int64>(OpenRecords->GetCommonSettings().ControlMode))
                : FString(TEXT("?"));
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("%s. A sensor started outside any recording ('%s', control mode %s) keeps the numbers for every "
                     "recording in this world while it stays started: shut it down for the next start to number the "
                     "world again from 1"), *Kept, *OpenRecords->GetSensorName(), *Mode);
        }
        else
        {
            UE_LOG(LogRealisticSensors, Log, TEXT("%s"), *Kept);
        }
        return false;
    }

    // An actor spawned or retagged since the last dispatch is labelled first, so it takes its place in name order, as
    // a fresh start of the same scene gives it (each capture dispatches first too).
    // Test: RealisticSensors.Labels.Numbers.QuietSessionStartNumbersASpawnOfTheSameTickInNameOrder.
    DispatchPendingRescans();
    // A numbering that begins: the setting is read again, so the draws go back to one at 255 numbers or fewer unless it
    // is on. No reader's frame is in flight, so no frame drawn twice is waiting for its second picture.
    // Test: RealisticSensors.Labels.Numbers.QuietSessionStartPutsTheDrawsBackToOne.
    bTwoDraws = bStartInstancesInTwoDraws;
    RenumberInstances();
    {
        // Each reader reads the new numbers (its own request is spent, as in rescan_world): no reader numbers again.
        TGuardValue<bool> Rescanning(bRescanningAllSensors, true);
        for (USemanticSegmentationSensor* Seg : Readers)
        {
            Seg->RebuildInstanceRecords();
        }
    }
    UE_LOG(LogRealisticSensors, Log,
        TEXT("%s: a quiet session start: the world numbered its instances again from 1 (%u, %d draw(s)) for %d instance "
             "reader(s)"),
        *Starter, NextInstanceID - 1, InstanceDraws(), Readers.Num());
    return true;
}

void USensorWorldSubsystem::RenumberInstances()
{
    check(IsInGameThread());
    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }
    // Registrations made against the earlier numbering go first: a stale one would point at a number that now
    // belongs to another mesh (an actor's forks reported under a cylinder's instance number). A host's goes back to the
    // host's id. Inside a recording, TrackedActors' next frame lists each written part whose number changed under its
    // old number ("renumbered", NumberActorInstances below) and writes it again under the new one; a part numbered as it
    // was is neither (ExportActorMetadata). Test: RealisticSensors.TrackedActors.Removed.RenumberedPartIsListedAndWrittenAgain.
    for (const TPair<FObjectKey, FRsActorLabel>& Pair : ActorLabels)
    {
        if (AActor* Numbered = Pair.Value.Actor.Get())
        {
            UnregisterNumberedComponents(*Numbered, /*bLabelLost*/ false);
        }
    }
    ActorLabels.Empty();
    ++LabelGeneration;   // the numbers are handed out again
    for (TPair<FObjectKey, FRsMeshLabel>& Pair : MeshLabels)
    {
        Pair.Value.InstanceID = 0;
    }
    NextInstanceID = 1;
    NextActorID = 1;
    // A numbering from 1 says its past-the-limit Warning once again. The draws stay as they are here (a rescan's
    // numbering, frames drawn twice may be in flight): they go back to one when the last instance reader leaves, or at
    // a quiet session start, which sets them before it calls this (NumberInstancesAgainAtSessionStart, RS ADR-0052).
    bPastTheLimitSaid = false;
    PastTheLimit = FPastTheLimit();

    // Name order, not load order: the numbers must not move when a map moves (Utilities/RsActorOrder.h).
    for (AActor* Actor : FRsActorOrder::SortedActors(World))
    {
        NumberActorInstances(Actor, ERsPartLeft::Renumbered);
    }
    SayPastTheLimit();
    UE_LOG(LogRealisticSensors, Log,
        TEXT("SensorWorldSubsystem: numbered %u instance(s) across %d actor(s), from 1 (per mesh, %d draw(s))"),
        NextInstanceID - 1, ActorLabels.Num(), InstanceDraws());
}

void USensorWorldSubsystem::NumberActorInstances(AActor* Actor, ERsPartLeft WhyNumberChanges)
{
    check(IsInGameThread());
    if (!Actor)
    {
        return;
    }
    TArray<UMeshComponent*> Labelled;
    Actor->GetComponents<UMeshComponent>(Labelled);
    Labelled.RemoveAll([this](const UMeshComponent* Mesh) { return ClassOfMesh(Mesh) == 0; });

    FRsActorLabel* Rec = ActorLabels.Find(FObjectKey(Actor));
    if (Rec && Rec->bNumbered)
    {
        if (Labelled.Num() == 0)
        {
            // Untagged, or retagged to no class: its registrations go; its numbers are kept for a retag. Inside a
            // recording, TrackedActors' next frame lists each written part ("untagged" / "unlabeled", LabelLostReason).
            // Test: RealisticSensors.TrackedActors.Removed.UntaggedActorListsItsPartsNotItself.
            Rec->bNumbered = false;
            UnregisterNumberedComponents(*Actor, /*bLabelLost*/ true);
            TArray<UMeshComponent*> Meshes;
            Actor->GetComponents<UMeshComponent>(Meshes);
            for (const UMeshComponent* Mesh : Meshes)
            {
                if (FRsMeshLabel* MeshRec = MeshLabels.Find(FObjectKey(Mesh)))
                {
                    LabelGeneration += MeshRec->InstanceID != 0 ? 1 : 0;   // a number given back (RS ADR-0052)
                    MeshRec->InstanceID = 0;
                }
            }
            return;
        }
        // A mesh that lost its OWN label while a sibling keeps one (an actor labelled by component tags) gives its number
        // back here: the test below reads the labelled meshes only, so it would keep the registration under a number no
        // mesh wears. Test: RealisticSensors.TrackedActors.Removed.PartThatLosesItsOwnLabelIsListed.
        UnregisterUnlabelledNumberedComponents(*Actor, Labelled);
        // Kept while every labelled mesh WEARS the number of its key as it is now, not merely has one in the history: a
        // tag edited back must put the mesh back on that key's number (RS ADR-0052).
        // Test: RealisticSensors.Labels.Records.PartTagEditedBackTakesItsFirstNumberAgain.
        const bool bKeeps = !Labelled.ContainsByPredicate([this, Rec](const UMeshComponent* Mesh)
        {
            const FRsMeshLabel& MeshRec = MeshLabels.FindChecked(FObjectKey(Mesh));
            const uint32 Given = Rec->FindGivenID(FRsActorLabel::KeyOf(Mesh->GetFName(), MeshRec));
            return Given == 0 || MeshRec.InstanceID != Given;
        });
        if (bKeeps)
        {
            return;   // every labelled mesh wears the number of its key
        }
        // Labels changed: numbered again below. A mesh left without a label is noted as such here; one numbered again
        // is noted below (WhyNumberChanges), one past the limit too (Unnumbered).
        UnregisterNumberedComponents(*Actor, /*bLabelLost*/ true);
    }
    if (Labelled.Num() == 0)
    {
        return;
    }
    if (!Rec)
    {
        Rec = &ActorLabels.Add(FObjectKey(Actor));
        Rec->Actor = Actor;
    }
    // One number per labelled mesh, in GetComponents order. The number lives in the world's record of the mesh alone: no
    // custom primitive data is written (RS ADR-0052; no plugin material or shader reads it since the material swap went),
    // so a mesh keeps whatever values its own asset or host gave it.
    // Test: RealisticSensors.Labels.Numbers.TrackedComponentsGoWithTheLastInstanceReader.
    for (UMeshComponent* Mesh : Labelled)
    {
        FRsMeshLabel& MeshRec = MeshLabels.FindChecked(FObjectKey(Mesh));
        const FRsActorLabel::FGivenKey Key = FRsActorLabel::KeyOf(Mesh->GetFName(), MeshRec);
        uint32 InstanceID = Rec->FindGivenID(Key);
        if (InstanceID == 0 && NextInstanceID <= RS::Labels::MaxInstanceNumber)
        {
            InstanceID = NextInstanceID++;
            Rec->GivenIDs.Add(Key, InstanceID);
            // RS ADR-0052: a number above 255 needs the high byte, so every capture with instances draws twice from here
            // until the last instance reader leaves or a quiet session start numbers the world again.
            bTwoDraws |= InstanceID > 255;
        }
        // One generation for labels and numbers (RS ADR-0052): a number handed out, taken up again or given back moves
        // it, so the instance tables are built again.
        LabelGeneration += MeshRec.InstanceID != InstanceID ? 1 : 0;
        MeshRec.InstanceID = InstanceID;
        if (InstanceID == 0)
        {
            // Past the limit (RS ADR-0052): no number and no record; during a loan it wears its class with the high byte
            // ClassOnlyHighByte, so it keeps its class in every picture, which needs two draws from here until the last
            // instance reader leaves or a quiet session start numbers the world again. Said once per numbering
            // (SayPastTheLimit).
            bTwoDraws = true;
            if (PastTheLimit.Count++ == 0)
            {
                PastTheLimit.FirstMesh = Mesh->GetName();
                PastTheLimit.FirstActor = Actor->GetName();
            }
            // A written part that had a number leaves it: its label stands, it has no number (TrackedActors' table).
            NotePartLeaving(Mesh, ERsPartLeft::Unnumbered);
            continue;
        }
        // If the number written for it was another, this is why it changed: a renumbering, or its label changed (the
        // note of a label lost or of a number gone is replaced; one numbered as it was is not listed at all).
        NotePartLeaving(Mesh, WhyNumberChanges);
        TrackComponent(Actor, Mesh, InstanceID, /*bForNumber*/ true);
    }
    Rec->bNumbered = true;
}

void USensorWorldSubsystem::StopNumbering()
{
    check(IsInGameThread());
    // The tracked components registered for the numbers go at once (a host's goes back to the host's id), inside the
    // world recorder's recording too: its next TrackedActors frame lists each written one ("unnumbered"), and a host's
    // is written again under its id (ExportActorMetadata). RS ADR-0052 decision 14 held this sweep back until the
    // recording ended, for one reason: TrackedActors could not say that a component is gone. It can now (`removed`),
    // and holding it back kept parts written under numbers no mesh wore, which a numbering that began again in the same
    // recording could hand to another part. RS ADR-0054 decision 10 supersedes that sentence of decision 14.
    // Tests: RealisticSensors.Labels.Numbers.TrackedComponentsGoWithTheLastInstanceReader,
    // .TrackedComponentsGoAtOnceInsideARecording, .NumberingStoppedInsideARecordingSweepsAtOnce,
    // .LastReaderLeavingSweepsAtOnceWhateverSessionRuns,
    // RealisticSensors.TrackedActors.Removed.NumberingStoppedInsideARecordingIsListed.
    ActorLabels.Empty();
    ++LabelGeneration;   // the numbers go: the instance tables are built again
    InstanceReaders.Empty();
    for (TPair<FObjectKey, FRsMeshLabel>& Pair : MeshLabels)
    {
        Pair.Value.InstanceID = 0;
    }
    NextInstanceID = 1;
    NextActorID = 1;
    bNumbering = false;
    bTwoDraws = false;   // one draw again (RS ADR-0052; a quiet session start is the other way back)
    bPastTheLimitSaid = false;
    PastTheLimit = FPastTheLimit();
    SweepNumberedComponents();
}

void USensorWorldSubsystem::SweepInstanceReaders()
{
    InstanceReaders.RemoveAll([this](const TWeakObjectPtr<const UObject>& R) { return !R.IsValid() || !IsLabelReader(R.Get()); });
    if (bNumbering && InstanceReaders.Num() == 0)
    {
        StopNumbering();
    }
}

void USensorWorldSubsystem::SayPastTheLimit()
{
    if (PastTheLimit.Count > 0 && !bPastTheLimitSaid)
    {
        bPastTheLimitSaid = true;
        static_assert(RS::Labels::MaxInstanceNumber == 65279, "the Warning below names the limit");
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SensorWorldSubsystem: %d labelled mesh(es) have no instance number: a world has 65,279. They keep their "
                 "class in every picture and are in no instance map (first: '%s' on '%s')."),
            PastTheLimit.Count, *PastTheLimit.FirstMesh, *PastTheLimit.FirstActor);
    }
    PastTheLimit = FPastTheLimit();
}

// ============================================================================
// The stencil loan (RS ADR-0052): instances drawn by stencil draws
// ============================================================================

bool USensorWorldSubsystem::IsInstanceReader(const UObject* Sensor) const
{
    check(IsInGameThread());
    return Sensor && bNumbering && IsLabelReader(Sensor)
        && InstanceReaders.ContainsByPredicate([Sensor](const TWeakObjectPtr<const UObject>& R) { return R.Get() == Sensor; });
}

int32 USensorWorldSubsystem::InstanceDraws() const
{
    if (!bNumbering)
    {
        return 1;
    }
    RefreshInstanceTables();   // the tables say 2 also for a class-only pair in the loan list
    return InstanceTables->Draws;
}

void USensorWorldSubsystem::RefreshInstanceTables() const
{
    if (InstanceTables.IsValid() && InstanceTablesGeneration == LabelGeneration)
    {
        return;
    }
    check(!bStencilsLent);   // nothing moves the generation during a loan: its writes are refused
    TSharedRef<FRsInstanceTables> Tables = MakeShared<FRsInstanceTables>();
    Tables->Draws = bNumbering && bTwoDraws ? 2 : 1;
    LoanList.Reset();
    // Only a world that numbers its meshes lends. The loan set is the world's records, not a sensor's list of what it
    // draws: a live mesh in it shows what the loan writes, a dead one is skipped.
    if (bNumbering)
    {
        Tables->ClassOfInstance.SetNumZeroed(static_cast<int32>(FMath::Min(NextInstanceID, RS::Labels::MaxInstanceNumber + 1)));
        LoanList.Reserve(MeshLabels.Num());
        for (const TPair<FObjectKey, FRsMeshLabel>& Pair : MeshLabels)
        {
            const FRsMeshLabel& Rec = Pair.Value;
            if (!Rec.Mesh.IsValid())
            {
                continue;
            }
            bool bOn = false;
            int32 Resting = 0;
            RestingOf(Rec, bOn, Resting);
            if (!bOn)
            {
                continue;   // shows no stencil: nothing to lend (a hand-stencilled mesh switched off)
            }
            const bool bLabelled = Rec.bTagged && Rec.ClassID > 0;
            uint16 Lent = 0;   // a mesh with no number shows 0: a thermal-only mesh, a mesh tagged with class 0
            if (bLabelled && Rec.InstanceID != 0 && Tables->ClassOfInstance.IsValidIndex(static_cast<int32>(Rec.InstanceID)))
            {
                Lent = static_cast<uint16>(Rec.InstanceID);
                Tables->ClassOfInstance[static_cast<int32>(Rec.InstanceID)] = Rec.ClassID;
            }
            else if (bLabelled)
            {
                // A labelled mesh with no number (past the limit): its class, and the high byte that says "no instance".
                // That pair reads only with two draws (one draw would read its class as an instance number), so the
                // tables draw twice whenever the list holds it, whatever the count of numbers (RS ADR-0052).
                // Test: RealisticSensors.Labels.Instances.ALabelledMeshWithoutANumberMakesTheWorldDrawTwice.
                Lent = static_cast<uint16>((RS::Labels::ClassOnlyHighByte << 8) | Rec.ClassID);
                Tables->Draws = 2;
            }
            LoanList.Add({ Rec.Mesh, Lent, Resting });
        }
    }
    else
    {
        Tables->ClassOfInstance.SetNumZeroed(1);
    }
    InstanceTables = Tables;
    InstanceTablesGeneration = LabelGeneration;
}

TSharedPtr<const FRsInstanceTables> USensorWorldSubsystem::GetInstanceTables() const
{
    check(IsInGameThread());
    RefreshInstanceTables();
    return InstanceTables;
}

bool USensorWorldSubsystem::LendInstanceStencils(ERsInstanceByte Byte)
{
    check(IsInGameThread());
    if (!bNumbering)
    {
        return false;   // nothing numbered: nothing to lend
    }
    RefreshInstanceTables();
    bStencilsLent = true;
    // Only the stencil value: it marks no render state dirty, and the custom depth pass takes it from the primitive's
    // proxy at draw, in call order with the capture's render (RS ADR-0052).
    for (const FLoanEntry& Entry : LoanList)
    {
        if (UMeshComponent* Mesh = Entry.Mesh.Get())
        {
            Mesh->SetCustomDepthStencilValue(Byte == ERsInstanceByte::Low ? (Entry.Lent & 0xFF) : (Entry.Lent >> 8));
        }
    }
    return true;
}

void USensorWorldSubsystem::ReturnLentStencils()
{
    check(IsInGameThread());
    if (!bStencilsLent)
    {
        return;
    }
    for (const FLoanEntry& Entry : LoanList)
    {
        if (UMeshComponent* Mesh = Entry.Mesh.Get())
        {
            Mesh->SetCustomDepthStencilValue(Entry.Resting);
        }
    }
    bStencilsLent = false;
}

// ============================================================================
// Thermal's private numbers (RS ADR-0051)
// ============================================================================

uint8 USensorWorldSubsystem::AcquirePrivateStencil(UMeshComponent* Mesh, const UObject* Thermal)
{
    check(IsInGameThread());
    check(!bStencilsLent);   // it writes a resting stencil (RS ADR-0052)
    if (!Mesh || !IsLabelReader(Thermal))
    {
        return 0;
    }
    // The record is made, with the mesh's true originals, before the world writes anything on it.
    FRsMeshLabel& Rec = TouchMeshLabel(Mesh);
    if (Rec.PrivateStencil == 0)
    {
        // From 255 down, skipping 0, the data asset's classes and every class or number the records hold (each tagged
        // mesh's class, each private number), in thermal's own request order. From the records, not the live stencils
        // (RS ADR-0052 decision 11). NOTE: the one case where this differs from the old live read: a tagged mesh whose
        // class is a bare number outside the data asset and that wears its own private number shows no stencil of that
        // class, so the live read handed the class out as another mesh's private number, a number its class comes back
        // to when the override goes; it is skipped now (also: a tagged mesh whose host switched custom depth off, and
        // a record whose mesh is dead, are skipped; an untagged mesh a host stencilled by hand after the walk is not).
        // Test: RealisticSensors.Labels.Numbers.PrivateNumberSkipsATaggedClassOutsideTheAsset.
        TSet<uint8> Used = ClassStencilsOf(GetLabelPalette());
        for (const TPair<FObjectKey, FRsMeshLabel>& Pair : MeshLabels)
        {
            const FRsMeshLabel& Other = Pair.Value;
            if (Other.bTagged)
            {
                Used.Add(Other.ClassID);
            }
            if (Other.PrivateStencil != 0)
            {
                Used.Add(Other.PrivateStencil);
            }
        }
        uint8 Private = 0;
        for (int32 Candidate = 255; Candidate >= 1 && Private == 0; --Candidate)
        {
            if (!Used.Contains(static_cast<uint8>(Candidate)))
            {
                Private = static_cast<uint8>(Candidate);
            }
        }
        if (Private == 0)
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("ThermalSensor: Stencil ID pool exhausted (all 255 IDs in use). Cannot allocate per-actor thermal "
                     "override."));
            return 0;
        }
        Rec.PrivateStencil = Private;
        // The tables read the number as the mesh's class, 0 for an unlabelled mesh (it shows in the class picture for
        // the first time, and must read as unlabelled), and follow a later class change: they are built from the record.
        ++LabelGeneration;
        WriteRestingLabel(Rec);
    }
    if (!Rec.PrivateHolders.ContainsByPredicate([Thermal](const TWeakObjectPtr<const UObject>& H) { return H.Get() == Thermal; }))
    {
        Rec.PrivateHolders.Add(TWeakObjectPtr<const UObject>(Thermal));
    }
    return Rec.PrivateStencil;
}

void USensorWorldSubsystem::ReleasePrivateStencil(FRsMeshLabel& Rec, const UObject* Thermal)
{
    check(IsInGameThread());
    if (Rec.PrivateStencil == 0)
    {
        return;
    }
    Rec.PrivateHolders.RemoveAll([Thermal](const TWeakObjectPtr<const UObject>& H) { return !H.IsValid() || H.Get() == Thermal; });
    if (Rec.PrivateHolders.Num() == 0)
    {
        ++LabelGeneration;   // the tables read the number as itself again
        Rec.PrivateStencil = 0;
        WriteRestingLabel(Rec);
    }
}

void USensorWorldSubsystem::ReleasePrivateStencils(const AActor* Actor, const UObject* Thermal)
{
    check(IsInGameThread());
    if (!Actor)
    {
        for (TPair<FObjectKey, FRsMeshLabel>& Pair : MeshLabels)
        {
            ReleasePrivateStencil(Pair.Value, Thermal);
        }
        return;
    }
    TArray<UMeshComponent*> Meshes;
    Actor->GetComponents<UMeshComponent>(Meshes);
    for (const UMeshComponent* Mesh : Meshes)
    {
        if (FRsMeshLabel* Rec = Mesh ? MeshLabels.Find(FObjectKey(Mesh)) : nullptr)
        {
            ReleasePrivateStencil(*Rec, Thermal);
        }
    }
}
