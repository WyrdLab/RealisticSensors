// ThermalLabelledVehicles.cpp — UThermalWorldSubsystem's watch over labelled vehicles (RS ADR-0064): which actors carry the
// label of a vehicle, and which of them drive. One that does is in use from then on (UThermalUseComponent::StartAsSeen).
#include "Control/ThermalWorldSubsystem.h"

#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "Components/InstancedSkinnedMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalUseComponent.h"
#include "Control/ThermalWorldLog.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Thermal/ThermalUseRecipes.h"

namespace
{
    /** Whether a mesh component draws many meshes: a car park drawn by one actor. */
    bool DrawsMany(const UMeshComponent& Mesh)
    {
        if (const UInstancedStaticMeshComponent* const Static = Cast<UInstancedStaticMeshComponent>(&Mesh)) { return Static->GetInstanceCount() > 1; }
        if (const UInstancedSkinnedMeshComponent* const Skinned = Cast<UInstancedSkinnedMeshComponent>(&Mesh)) { return Skinned->GetInstanceCount() > 1; }
        return false;
    }
}

FName UThermalWorldSubsystem::FindUseRecipeForLabel(TConstArrayView<UThermalUseRecipes*> Assets, const FString& Label)
{
    for (const UThermalUseRecipes* Asset : Assets)
    {
        if (!Asset) { continue; }
        for (const FThermalUseRecipe& Recipe : Asset->Recipes)
        {
            if (!Recipe.Name.IsNone() && Recipe.StandsFor(Label) && FindUseRecipe(Assets, Recipe.Name) == &Recipe) { return Recipe.Name; }
        }
    }
    return NAME_None;
}

void UThermalWorldSubsystem::ReadLabelLater(AActor* Actor)
{
    if (!bEnablePhysics) { bReadAllLabels = true; }
    else if (Actor) { LabelsToRead.Add(Actor); }
}

TPair<FName, FString> UThermalWorldSubsystem::VehicleOf(const AActor& Actor, FLabelRecipes& Known, bool& bCrowd) const
{
    // The class of its meshes, as segmentation has it (USensorWorldSubsystem::ClassOfMeshNow): the first mesh of a class some
    // recipe stands for. Meshes without a tag of their own share their actor's class: one of them is asked, and none where the
    // actor has no tag either.
    const USensorWorldSubsystem* const Labels = GetWorld()->GetSubsystem<USensorWorldSubsystem>();
    if (!Labels) { return {}; }
    TInlineComponentArray<UMeshComponent*> Meshes(&Actor);
    bool bAsked = Actor.Tags.Num() == 0;
    for (const UMeshComponent* Mesh : Meshes)
    {
        const bool bPlain = Mesh->ComponentTags.Num() == 0, bMany = DrawsMany(*Mesh);
        if (bPlain && bAsked) { continue; }
        bAsked |= bPlain && !bMany;
        const uint8 ClassID = Labels->ClassOfMeshNow(Mesh);
        if (ClassID == 0) { continue; }
        const TPair<FName, FString>* Recipe = Known.OfClass.Find(ClassID);
        if (!Recipe)
        {
            if (!Known.Assets.IsSet()) { Known.Assets = LoadUseRecipes(); }
            const USemanticPaletteAsset* const Palette = USensorWorldSubsystem::ResolveLabelPalette(Mesh);
            const FSemanticClassEntry* const Entry = Palette ? Palette->Classes.FindByPredicate([ClassID](const FSemanticClassEntry& E) { return E.ClassID == ClassID; }) : nullptr;
            const FString Label = Entry ? Entry->ClassName.TrimStartAndEnd() : FString();
            Recipe = &Known.OfClass.Add(ClassID, { FindUseRecipeForLabel(*Known.Assets, Label), Label });
        }
        if (Recipe->Key.IsNone()) { continue; }
        // NOTE: one of many instances cannot be warm by itself: heat lies on an actor, and all of them are this one's.
        if (bMany) { bCrowd = true; continue; }
        return *Recipe;
    }
    return {};
}

bool UThermalWorldSubsystem::IsPartOfVehicle(const AActor& Actor, FLabelRecipes& Known) const
{
    for (const AActor* On = Actor.GetAttachParentActor(); On; On = On->GetAttachParentActor())
    {
        const UThermalUseComponent* const Use = On->FindComponentByClass<UThermalUseComponent>();
        bool bCrowd = false;
        if ((Use && !Use->bMadeForPrints) || HasUseTag(*On) || !VehicleOf(*On, Known, bCrowd).Key.IsNone()) { return true; }
    }
    return false;
}

void UThermalWorldSubsystem::ReadVehicleLabel(AActor& Actor, FLabelRecipes& Known)
{
    TPair<FName, FString> Found;
    bool bCrowd = false;
    if (bWarmLabelledVehicles && !HasUseTag(Actor))
    {
        Found = VehicleOf(Actor, Known, bCrowd);
        if (!Found.Key.IsNone() && IsPartOfVehicle(Actor, Known)) { Found.Key = NAME_None; }
        else { Known.Crowds += bCrowd && Found.Key.IsNone(); }
    }

    UThermalUseComponent* const Use = Actor.FindComponentByClass<UThermalUseComponent>();
    const bool bByLabel = Use && Use->IsByLabel();
    if (bByLabel && Use->Recipe != Found.Key) { EndUse(*Use); }   // another label, or none
    else if (bByLabel)   // it has driven already
    {
        ++Known.Vehicles;
        Found.Key = NAME_None;
    }
    else if (Use && !Use->bMadeForPrints) { Found.Key = NAME_None; }   // somebody has said what it does
    Known.Vehicles += !Found.Key.IsNone();
    if (Found.Key.IsNone())
    {
        WatchedVehicles.Remove(&Actor);
        return;
    }
    FWatchedVehicle* Watched = WatchedVehicles.Find(&Actor);
    if (!Watched)
    {
        Watched = &WatchedVehicles.Add(&Actor);
        Watched->Driving.Step(Actor.GetActorTransform(), 1.0);   // where it is before the next step
    }
    Watched->Recipe = Found.Key;
    Watched->Label = Found.Value;
}

void UThermalWorldSubsystem::ReadAllVehicleLabels()
{
    bReadAllLabels = false;
    bWarmWhenRead = bWarmLabelledVehicles;
    RecipesWhenRead = UThermalUseRecipes::Edits;
    LabelsToRead.Reset();
    FLabelRecipes Known;
    for (TActorIterator<AActor> It(GetWorld()); It; ++It) { ReadVehicleLabel(**It, Known); }
    const FIntPoint Now(Known.Vehicles, Known.Crowds);
    if (Now == SaidVehicles) { return; }
    SaidVehicles = Now;
    if (!bWarmLabelledVehicles)
    {
        UE_LOG(LogThermalWorld, Log, TEXT("Heat from use: labelled vehicles are no longer warm by themselves (bWarmLabelledVehicles is off); those with a tag or a component of their own are as before."));
        return;
    }
    UE_LOG(LogThermalWorld, Log, TEXT("Heat from use: %d object(s) carry the label of a vehicle and no RS_ThermalUse= tag; each is warm from when it has been seen to drive ")
        TEXT("(RS_ThermalUse=off keeps one out, bWarmLabelledVehicles=False under [/Script/RealisticSensors.ThermalWorldSubsystem] all).%s"), Known.Vehicles,
        Known.Crowds > 0 ? *FString::Printf(TEXT(" %d more draw many instances each, which cannot be warm by themselves."), Known.Crowds) : TEXT(""));
}

void UThermalWorldSubsystem::WatchVehicles(const float Dt_s)
{
    // Here, not where the tags are read: by now the world has labelled what came or was tagged again.
    if (bReadAllLabels || bWarmWhenRead != bWarmLabelledVehicles || RecipesWhenRead != UThermalUseRecipes::Edits) { ReadAllVehicleLabels(); }
    else if (LabelsToRead.Num() > 0)
    {
        // Taken first: a component that goes here asks for its actor's labels again.
        const TSet<TWeakObjectPtr<AActor>> ToRead = MoveTemp(LabelsToRead);
        LabelsToRead.Reset();
        FLabelRecipes Known;
        for (const TWeakObjectPtr<AActor>& Weak : ToRead)
        {
            if (AActor* const Actor = Weak.Get()) { ReadVehicleLabel(*Actor, Known); }
        }
    }

    TArray<TPair<AActor*, FWatchedVehicle>> Driving;
    for (auto It = WatchedVehicles.CreateIterator(); It; ++It)
    {
        AActor* const Actor = It.Key().Get();
        if (!Actor) { It.RemoveCurrent(); continue; }
        RS::Thermal::Use::FDriving& Seen = It.Value().Driving;
        Seen.Step(Actor->GetActorTransform(), Dt_s);
        if (!Seen.Drives()) { continue; }
        if (!UThermalUseComponent::DrivesAlongItsLength(*Actor, Seen.Front()))   // pushed or carried sideways
        {
            Seen = RS::Thermal::Use::FDriving();
            Seen.Step(Actor->GetActorTransform(), Dt_s);
            continue;
        }
        if (Actor->GetAttachParentActor())   // attached since its label was read
        {
            FLabelRecipes Known;
            if (IsPartOfVehicle(*Actor, Known)) { It.RemoveCurrent(); continue; }
        }
        Driving.Emplace(Actor, MoveTemp(It.Value()));
        It.RemoveCurrent();
    }
    for (const TPair<AActor*, FWatchedVehicle>& One : Driving)   // after the walk: what a component's making tells others may change the list
    {
        UThermalUseComponent* Use = One.Key->FindComponentByClass<UThermalUseComponent>();
        if (!Use)
        {
            Use = NewObject<UThermalUseComponent>(One.Key);
            Use->RegisterComponent();
            One.Key->AddInstanceComponent(Use);
        }
        else if (!Use->bMadeForPrints) { continue; }   // one that was made by hand meanwhile
        Use->bMadeForPrints = false;
        Use->StartAsSeen(One.Value.Label, One.Value.Recipe, One.Value.Driving);
    }
}
