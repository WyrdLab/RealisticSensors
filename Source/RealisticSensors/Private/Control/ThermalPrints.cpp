// ThermalPrints.cpp — UThermalWorldSubsystem's door for prints (RS ADR-0063): where a touch lies on an actor, what material it
// lies on, and the component that holds it from then on (UThermalUseComponent::AddPrint).
#include "Control/ThermalWorldSubsystem.h"

#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalUseComponent.h"
#include "Control/ThermalWorldLog.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "StaticMeshResources.h"
#include "Thermal/MaterialThermalLibrary.h"
#include "Thermal/SlotKeyResolve.h"
#include "Thermal/ThermalPictures.h"
#include "Thermal/ThermalPrint.h"
#include "UObject/UObjectIterator.h"

using namespace RS::Thermal::Print;

namespace
{
    /** A point on an actor's mesh. */
    struct FTouchPoint
    {
        UMeshComponent* Mesh = nullptr;
        /** The material slot there, and how sure that is. */
        int32 Slot = 0;
        FString SlotFrom;
    };

    /** The slot of a static mesh that a triangle of its collision belongs to, or INDEX_NONE. */
    int32 SlotOfFace(const UStaticMeshComponent& Component, const int32 Face)
    {
        const UStaticMesh* const Mesh = Component.GetStaticMesh();
        int32 Section = INDEX_NONE;
        if (Face == INDEX_NONE || !Mesh || !Mesh->GetRenderData() || !Component.GetMaterialFromCollisionFaceIndex(Face, Section)) { return INDEX_NONE; }
        const int32 LOD = FMath::Clamp(Mesh->LODForCollision, 0, Mesh->GetRenderData()->LODResources.Num() - 1);
        const FStaticMeshSectionArray& Sections = Mesh->GetRenderData()->LODResources[LOD].Sections;
        return Sections.IsValidIndex(Section) ? Sections[Section].MaterialIndex : INDEX_NONE;
    }

    /**
     * The visible mesh a point lies on. The nearest one whose collision a line through the surface meets; else, since a mesh may
     * have none, the smallest whose box holds the point.
     * @param Actor     The actor.
     * @param Only      One mesh to look at alone; null: all of the actor's.
     * @param Point     The point in the world.
     * @param Normal    The way out of the surface there, unit.
     * @param Reach_cm  How far the surface may lie from the point.
     * @return False when there is none.
     */
    bool FindTouched(const AActor& Actor, const UMeshComponent* Only, const FVector& Point, const FVector& Normal, const double Reach_cm, FTouchPoint& Out)
    {
        FCollisionQueryParams Query(SCENE_QUERY_STAT(RsThermalPrint), /*bInTraceComplex=*/true);
        Query.bReturnFaceIndex = true;
        double Nearest = MAX_dbl, Smallest = MAX_dbl;
        int32 Face = INDEX_NONE;
        TInlineComponentArray<UMeshComponent*> Meshes(&Actor);
        Meshes.RemoveAll([Only](const UMeshComponent* Mesh) { return !Mesh->IsRegistered() || !Mesh->IsVisible() || (Only && Mesh != Only); });
        for (UMeshComponent* Mesh : Meshes)
        {
            FHitResult Hit;
            if (Mesh->LineTraceComponent(Hit, Point + Normal * Reach_cm, Point - Normal * Reach_cm, Query))
            {
                const double Away = FMath::Abs(FVector::DotProduct(Hit.ImpactPoint - Point, Normal));
                if (Away < Nearest) { Nearest = Away; Out.Mesh = Mesh; Face = Hit.FaceIndex; }
            }
        }
        const bool bMet = Out.Mesh != nullptr;
        for (UMeshComponent* Mesh : bMet ? TConstArrayView<UMeshComponent*>() : TConstArrayView<UMeshComponent*>(Meshes))
        {
            const FBox Box = Mesh->CalcBounds(FTransform::Identity).GetBox();   // along its own axes
            const FVector Scale = Mesh->GetComponentTransform().GetScale3D().GetAbs().ComponentMax(FVector(UE_KINDA_SMALL_NUMBER));
            const FVector At = Mesh->GetComponentTransform().InverseTransformPosition(Point);
            if (Box.ExpandBy(FVector(Reach_cm) / Scale).IsInsideOrOn(At) && Mesh->Bounds.SphereRadius < Smallest)
            {
                Smallest = Mesh->Bounds.SphereRadius;
                Out.Mesh = Mesh;
            }
        }
        if (!Out.Mesh) { return false; }
        if (Out.Mesh->GetNumMaterials() <= 1) { Out.SlotFrom = TEXT("its mesh's only slot"); return true; }
        const UStaticMeshComponent* const Static = Cast<UStaticMeshComponent>(Out.Mesh);
        const int32 Slot = bMet && Static ? SlotOfFace(*Static, Face) : INDEX_NONE;
        Out.Slot = FMath::Max(Slot, 0);
        Out.SlotFrom = Slot != INDEX_NONE ? TEXT("the slot at the point") : TEXT("its mesh's first slot (which one lies at the point cannot be told)");
        return true;
    }

    /** The world's thermal sensor that says what things are made of: one with a material library before one without, then the
     *  first by name; the class's defaults with none. */
    const UThermalSensor& SensorOf(const UWorld& World)
    {
        const UThermalSensor* First = nullptr;
        for (TObjectIterator<UThermalSensor> It; It; ++It)
        {
            const UThermalSensor* const Sensor = *It;
            if (Sensor->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject) || !Sensor->IsRegistered()
                || Sensor->GetWorld() != &World) { continue; }
            const bool bHas = Sensor->Config.MaterialLibrary != nullptr, bFirstHas = First && First->Config.MaterialLibrary;
            if (!First || (bHas != bFirstHas ? bHas : Sensor->GetPathName() < First->GetPathName())) { First = Sensor; }
        }
        return First ? *First : *GetDefault<UThermalSensor>();
    }

    /** The entry of the class a mesh is labelled with; null when it has no label. */
    const FSemanticClassEntry* LabelOf(const UMeshComponent& Mesh)
    {
        const USensorWorldSubsystem* const Labels = Mesh.GetWorld()->GetSubsystem<USensorWorldSubsystem>();
        const uint8 ClassID = Labels ? Labels->ClassOfMeshNow(&Mesh) : 0;
        const USemanticPaletteAsset* const Palette = ClassID > 0 ? USensorWorldSubsystem::ResolveLabelPalette(&Mesh) : nullptr;
        return Palette ? Palette->Classes.FindByPredicate([ClassID](const FSemanticClassEntry& Entry) { return Entry.ClassID == ClassID; }) : nullptr;
    }

    /** The thermal type of a mesh's slot, by the rungs the thermal sensor reads (UThermalSensor::ResolvePerSlotMID): the actor's
     *  own override, the library's binding of the mesh, the library's binding of the material, then what holds for all of it: the
     *  actor's RS_Thermal= tag (a preset's name, or a thickness beside its other keys) on top of its label's class, or that alone.
     *  @return False when no rung names one. */
    bool TypeOfSlot(const UMeshComponent& Mesh, const int32 Slot, const UThermalSensor& Sensor, FTouched& Out, FString& OutName)
    {
        const UMaterialThermalLibrary* const Library = Sensor.Config.MaterialLibrary;
        const AActor* const Owner = Mesh.GetOwner();
        const TArray<FName> SlotNames = Mesh.GetMaterialSlotNames();
        auto Take = [&](const FName Type)
        {
            const FMaterialTypeEntry* const Entry = Library && !Type.IsNone() ? Library->FindType(Type) : nullptr;
            if (Entry) { Out = TouchedOf(*Entry); OutName = Entry->TypeName.ToString(); }
            return Entry != nullptr;
        };
        const UThermalObjectComponent* Object = UThermalSensor::FindTemperatureOwningComponent(Owner);
        if (!Object) { Object = Owner->FindComponentByClass<UThermalObjectComponent>(); }
        if (Object)
        {
            for (const FThermalSlotOverride& Override : Object->SlotOverrides)
            {
                if (!ResolveOverrideSlotIndices(SlotNames, Override.SlotName, Override.SlotIndex).Contains(Slot)) { continue; }
                if (!Override.TypeName.IsNone())
                {
                    if (Take(Override.TypeName)) { return true; }
                    continue;
                }
                FMaterialTypeEntry Inline;
                Inline.Thermal = Override.InlineThermal;
                Inline.ThermalPreset = Override.ThermalPreset;
                Out = TouchedOf(Inline);
                OutName = TEXT("the actor's own override");
                return true;
            }
        }
        if (Library)
        {
            const UStaticMeshComponent* const Static = Cast<UStaticMeshComponent>(&Mesh);
            const USkinnedMeshComponent* const Skinned = Cast<USkinnedMeshComponent>(&Mesh);
            const UObject* const Asset = Static ? static_cast<const UObject*>(Static->GetStaticMesh()) : Skinned ? Skinned->GetSkinnedAsset() : nullptr;
            if (Take(Library->ResolveMeshSlotType(Asset, SlotNames, Slot))) { return true; }
            TMap<const UMaterialInterface*, FName> ByMaterial;
            Library->BuildReverseMap(ByMaterial);
            if (Take(ResolveTypeForMaterial(Mesh.GetMaterial(Slot), ByMaterial))) { return true; }
        }
        FString Tag;
        const bool bTag = UThermalSensor::FindThermalOverrideTag(Owner, Sensor.Config.ThermalTagPrefix, Tag);
        const FSemanticClassEntry* Label = LabelOf(Mesh);
        if (bTag)   // the tag is the actor's: it changes the class of its first labelled mesh
        {
            TInlineComponentArray<UMeshComponent*> Meshes(Owner);
            Label = nullptr;
            for (int32 i = 0; i < Meshes.Num() && !Label; ++i) { Label = LabelOf(*Meshes[i]); }
        }
        FTouched OfLabel;
        const bool bLabel = Label && TouchedOf(Label->Thermal, Label->ThermalPreset, OfLabel);
        if (bTag)
        {
            FMaterialThermal Tagged = Label ? Label->Thermal : FMaterialThermal();
            if (bLabel)
            {
                Tagged.Conductivity_W_per_mK = static_cast<float>(OfLabel.Conductivity_W_per_mK);
                Tagged.Density_kg_per_m3 = static_cast<float>(OfLabel.Density_kg_per_m3);
                Tagged.SpecificHeat_J_per_kgK = static_cast<float>(OfLabel.SpecificHeat_J_per_kgK);
                Tagged.Thickness_mm = static_cast<float>(OfLabel.Thickness_mm);
            }
            FThermalOverrideSetFlags Set;
            if (Sensor.ParseMaterialThermalOverride(Tag, Tagged, Set) && TouchedOf(Tagged, Out) && !(bLabel && Out == OfLabel))
            {
                OutName = FString::Printf(TEXT("%s%s"), *Sensor.Config.ThermalTagPrefix, *Tag);
                return true;
            }
        }
        if (!bLabel) { return false; }
        Out = OfLabel;
        OutName = FString::Printf(TEXT("the label %s"), *Label->ClassName);
        return true;
    }

    /** The first number or vector of a print that is not finite. */
    FName NotFinite(const FThermalPrint& P)
    {
        for (const TPair<const TCHAR*, FVector>& V : { TPair<const TCHAR*, FVector>(TEXT("Position"), P.Position), { TEXT("Normal"), P.Normal },
                 { TEXT("HalfSize_cm"), P.HalfSize_cm }, { TEXT("To"), P.To } })
        {
            if (V.Value.ContainsNaN()) { return V.Key; }
        }
        for (const TPair<const TCHAR*, double>& V : { TPair<const TCHAR*, double>(TEXT("Turn_deg"), P.Turn_deg), { TEXT("Between_s"), P.Between_s },
                 { TEXT("SoftEdge"), P.SoftEdge }, { TEXT("Touch_C"), P.Touch_C }, { TEXT("Touched_s"), P.Touched_s }, { TEXT("Ago_s"), P.Ago_s },
                 { TEXT("FirstShare"), P.FirstShare }, { TEXT("HalfLeft_s"), P.HalfLeft_s }, { TEXT("LayoutFrom"), P.LayoutFrom.X + P.LayoutFrom.Y },
                 { TEXT("LayoutTo"), P.LayoutTo.X + P.LayoutTo.Y } })
        {
            if (!FMath::IsFinite(V.Value)) { return V.Key; }
        }
        return NAME_None;
    }
}

bool UThermalWorldSubsystem::AddThermalPrint(AActor* Actor, const FThermalPrint& Print, FThermalPrintResult& Result, FString& Error)
{
    Result = FThermalPrintResult();
    Error.Reset();
    auto Refuse = [&](const TCHAR* Setting, const FString& Why)
    {
        Result.Refused = Setting;
        Error = Why;
        return false;
    };
    UWorld* const World = GetWorld();
    if (!IsValid(Actor) || !World || Actor->GetWorld() != World) { return Refuse(TEXT("Actor"), TEXT("there is no such actor in this world")); }

    // What was asked, before anything of the world is looked at.
    const bool bStrip = Print.Shape == EThermalPrintShape::Strip, bPicture = Print.Shape == EThermalPrintShape::Picture;
    if (const FName Bad = NotFinite(Print); !Bad.IsNone()) { return Refuse(*Bad.ToString(), FString::Printf(TEXT("%s is not a finite number"), *Bad.ToString())); }
    if (Print.Normal.IsZero()) { return Refuse(TEXT("Normal"), TEXT("Normal is 0: it says which way the surface faces")); }
    if (!(Print.Touched_s > 0.0f)) { return Refuse(TEXT("Touched_s"), TEXT("Touched_s must be above 0")); }
    if (Print.Touch_C <= -273.15f) { return Refuse(TEXT("Touch_C"), TEXT("Touch_C is below the absolute zero")); }
    if (Print.Ago_s < 0.0f) { return Refuse(TEXT("Ago_s"), TEXT("Ago_s must be 0 or more")); }
    if (Print.FirstShare < 0.0f || Print.FirstShare > 1.0f) { return Refuse(TEXT("FirstShare"), TEXT("FirstShare must be above 0 and at most 1 (0: calculated)")); }
    if (Print.HalfLeft_s < 0.0f) { return Refuse(TEXT("HalfLeft_s"), TEXT("HalfLeft_s must be above 0 (0: calculated)")); }
    for (const int32 Axis : { 0, 1, 2 })
    {
        if ((Axis == 0 && bStrip) || (Print.HalfSize_cm[Axis] >= MinHalfSize_cm && Print.HalfSize_cm[Axis] <= MaxHalfSize_cm)) { continue; }
        return Refuse(TEXT("HalfSize_cm"), FString::Printf(TEXT("each half size must be from %g to %.0f cm"), MinHalfSize_cm, MaxHalfSize_cm));
    }
    if (bPicture)
    {
        if (!Cast<UTexture2D>(Print.Picture) && !Cast<UTextureRenderTarget2D>(Print.Picture))
        {
            return Refuse(TEXT("Picture"), Print.Picture ? FString::Printf(TEXT("'%s' is no plain 2D texture"), *Print.Picture->GetName())
                : FString(TEXT("a print with the shape of a picture needs a Picture")));
        }
        if (Print.PictureLay == EThermalPictureLay::ByTexture && !Print.LayoutTo.ComponentwiseAllGreaterThan(Print.LayoutFrom))
        {
            return Refuse(TEXT("LayoutTo"), TEXT("LayoutTo must be beyond LayoutFrom both ways"));
        }
    }

    // Its place in the world.
    const USceneComponent* Frame = nullptr;
    FName Socket;
    FTransform ToWorld = FTransform::Identity;
    if (!Print.On.IsNone())
    {
        if (!UThermalUseComponent::FindPart(*Actor, Print.On, Frame, Socket))
        {
            return Refuse(TEXT("On"), FString::Printf(TEXT("'%s' has no component, bone or socket '%s'"), *Actor->GetName(), *Print.On.ToString()));
        }
        const FTransform Part = Frame->GetSocketTransform(Socket);
        ToWorld = FTransform(Part.GetRotation(), Part.GetLocation());
    }
    // By its largest part first: the square of a very short or very long one is 0 or infinite.
    const FVector Out = ToWorld.TransformVectorNoScale((Print.Normal / Print.Normal.GetAbsMax()).GetSafeNormal());
    FVector Middle = ToWorld.TransformPosition(Print.Position), Half = Print.HalfSize_cm;
    FQuat Turn;
    if (bStrip)
    {
        const FVector Along = ToWorld.TransformPosition(Print.To) - Middle;
        if (Print.Between_s < 0.0f) { return Refuse(TEXT("Between_s"), TEXT("Between_s must be 0 or more")); }
        if (FVector::CrossProduct(Along, Out).Size() < 0.1) { return Refuse(TEXT("To"), TEXT("a strip needs its two ends apart along the surface")); }
        if (!(Along.Size() <= 2.0 * MaxHalfSize_cm)) { return Refuse(TEXT("To"), FString::Printf(TEXT("a strip is at most %.0f cm long"), 2.0 * MaxHalfSize_cm)); }
        Middle += 0.5 * Along;
        Half.X = 0.5 * Along.Size();
        Turn = FRotationMatrix::MakeFromXZ(Along, Out).ToQuat();
    }
    else
    {
        // Its upper edge toward the world's up; where the surface lies flat, toward +X.
        constexpr double Flat = 0.9;
        const FVector Up = FMath::Abs(Out.Z) > Flat ? FVector::ForwardVector : FVector::UpVector;
        const FVector Down = -FVector::VectorPlaneProject(Up, Out).GetSafeNormal();
        Turn = FQuat(Out, FMath::DegreesToRadians(Print.Turn_deg)) * FRotationMatrix::MakeFromYZ(Down, Out).ToQuat();
    }
    const bool bWrapped = bPicture && Print.PictureLay == EThermalPictureLay::Wrapped;
    const FTransform Pose(Turn, bWrapped ? Middle - Out * Half.Z : Middle);   // wrapped: on the pipe's axis

    // What lies there.
    FTouchPoint At;
    if (!FindTouched(*Actor, Cast<UMeshComponent>(Frame), Middle, Out, bWrapped ? RS::Thermal::Use::WrapReach * Half.Z : Half.Z, At))
    {
        return Refuse(TEXT("Position"), FString::Printf(TEXT("there is nothing of '%s' to touch at (%.1f, %.1f, %.1f): no visible mesh of it lies there. ")
            TEXT("A landscape takes no prints."), *Actor->GetName(), Middle.X, Middle.Y, Middle.Z));
    }
    if (!Frame)
    {
        Frame = At.Mesh;
        if (const USkinnedMeshComponent* const Skinned = Cast<USkinnedMeshComponent>(At.Mesh)) { Socket = Skinned->FindClosestBone(Middle); }
    }

    // What it is made of.
    FTouched Touched;
    const UThermalSensor& Sensor = SensorOf(*World);
    const UMaterialThermalLibrary* const Library = Sensor.Config.MaterialLibrary;
    if (!Print.Material.IsNone())
    {
        EThermalMaterialPreset Preset;
        if (const FMaterialTypeEntry* const Entry = Library ? Library->FindType(Print.Material) : nullptr)
        {
            Touched = TouchedOf(*Entry);
            Result.Material = Entry->TypeName.ToString();
            Result.MaterialFrom = TEXT("named, a type of the sensor's library");
        }
        else if (UThermalSensor::TryParsePresetName(Print.Material.ToString(), Preset) && TouchedOf(GetThermalPresetProperties(Preset), Touched))
        {
            Result.Material = StaticEnum<EThermalMaterialPreset>()->GetNameStringByValue(static_cast<int64>(Preset));
            Result.MaterialFrom = TEXT("named, a preset");
        }
        else
        {
            return Refuse(TEXT("Material"), FString::Printf(TEXT("'%s' is neither a type of the thermal sensor's library (%s) nor a preset one can touch"),
                *Print.Material.ToString(), !Library ? TEXT("none is set") : *FString::JoinBy(Library->Types, TEXT(", "),
                    [](const FMaterialTypeEntry& Type) { return Type.TypeName.ToString(); })));
        }
    }
    else if (TypeOfSlot(*At.Mesh, At.Slot, Sensor, Touched, Result.Material)) { Result.MaterialFrom = At.SlotFrom; }
    else
    {
        Result.Material = TEXT("Concrete");
        Result.MaterialFrom = TEXT("assumed: no thermal type is known for what was touched");
        const FString Which = GetPathNameSafe(At.Mesh->GetMaterial(At.Slot));
        bool bSaid = false;
        PrintMaterialsAssumed.Add(Which, &bSaid);
        if (!bSaid)
        {
            UE_LOG(LogThermalWorld, Warning, TEXT("Print on '%s': no thermal type is known for its material '%s', so the print fades as on concrete, 100 mm. ")
                TEXT("Bind the material to a type of the thermal sensor's library, give the actor a label or a tag such as RS_Thermal=Plaster, or name what was touched. Said once a material."),
                *Actor->GetName(), *Which);
        }
    }

    UThermalUseComponent* Use = Actor->FindComponentByClass<UThermalUseComponent>();
    if (Use && RS::Thermal::Use::MaxPrintsBeside(Use->NumSpots()) == 0)
    {
        return Refuse(TEXT("Actor"), FString::Printf(TEXT("'%s' carries %d warm spots, which leave no room for a print"), *Actor->GetName(), Use->NumSpots()));
    }
    if (!Use)
    {
        Use = NewObject<UThermalUseComponent>(Actor);
        Use->Recipe = NAME_None;
        Use->bMadeForPrints = true;
        Use->RegisterComponent();
        Actor->AddInstanceComponent(Use);
    }
    Result.Id = ++LastPrintId;
    Result.bKept = Use->AddPrint(Print, Result.Id, *Frame, Socket, Pose, Half, Touched, Result.WhyNotKept);
    if (!Result.bKept) { DropEmptyPrintHolders(); }
    Result.Component = At.Mesh->GetFName();
    const TSharedRef<const FFade> Fade = FFade::Shared(Touched, Print.Toucher, Print.Touched_s);
    Result.FirstShare = static_cast<float>(Print.FirstShare > 0.0f ? Print.FirstShare : Fade->ShareAt(0.0));
    Result.HalfLeft_s = static_cast<float>(Print.HalfLeft_s > 0.0f ? Print.HalfLeft_s : Fade->HalfLeft_s());
    if (bPicture && Result.bKept)
    {
        // Waited for here, as a recipe's pictures are at a recording's start: a print is strongest in its first pictures.
        UTexture* const Picture = Print.Picture;
        if (RS::Thermal::Pictures::WaitFor(MakeArrayView(&Picture, 1)).Num() > 0)
        {
            UE_LOG(LogThermalWorld, Warning, TEXT("Print on '%s': its picture '%s' is not ready; the print is not drawn until it is."), *Actor->GetName(), *Picture->GetName());
        }
    }
    UE_LOG(LogThermalWorld, Log, TEXT("Print %d on '%s' (%s%s): %.1f C for %.3g s on %s (%s); %.0f %% of the difference at first, half of it left after %.3g s.%s"),
        Result.Id, *Actor->GetName(), *Result.Component.ToString(), Socket.IsNone() ? TEXT("") : *(TEXT(", ") + Socket.ToString()), Print.Touch_C, Print.Touched_s,
        *Result.Material, *Result.MaterialFrom, 100.0f * Result.FirstShare, Result.HalfLeft_s,
        Result.bKept ? TEXT("") : *FString::Printf(TEXT(" Not kept: %s."), *Result.WhyNotKept));
    return true;
}

int32 UThermalWorldSubsystem::ClearThermalPrints(AActor* Actor, const int32 Id)
{
    int32 Went = 0;
    for (const TWeakObjectPtr<UThermalUseComponent>& Use : ThermalUses)
    {
        if (Use.IsValid() && (!Actor || Use->GetOwner() == Actor)) { Went += Use->RemovePrints(Id); }
    }
    DropEmptyPrintHolders();
    return Went;
}

void UThermalWorldSubsystem::DropEmptyPrintHolders()
{
    // Found first: destroying one takes it, and every other that is gone, out of the list.
    TArray<UThermalUseComponent*, TInlineAllocator<16>> Empty;
    for (const TWeakObjectPtr<UThermalUseComponent>& Weak : ThermalUses)
    {
        UThermalUseComponent* const Use = Weak.Get();
        if (Use && Use->bMadeForPrints && !Use->HoldsAnything()) { Empty.Add(Use); }
    }
    for (UThermalUseComponent* const Use : Empty) { Use->DestroyComponent(); }
}
