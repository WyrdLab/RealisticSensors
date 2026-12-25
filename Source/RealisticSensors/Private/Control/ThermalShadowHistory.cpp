// ThermalShadowHistory.cpp — see Control/ThermalShadowHistory.h.
#include "Control/ThermalShadowHistory.h"
#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldLog.h"
#include "Control/ThermalWorldSubsystem.h"

#include "Components/PrimitiveComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/TextureRenderTarget2D.h"
#include "EngineUtils.h"       // TActorIterator
#include "GameFramework/Actor.h"
#include "RenderingThread.h"
#include "RHIUtilities.h"      // TransitionAndCopyTexture
#include "TextureResource.h"

namespace
{
    /** The history whose maps the atlas holds: the atlas is one asset of the plugin, so one world of the process has
     *  shadow memory at a time. */
    TWeakObjectPtr<URsThermalShadowHistory> GAtlasOwner;

    /** Is this a surface whose shape moves: a skinned mesh, unless nothing can move its bones (no animation instance, no
     *  physics, no leader)? One like that, such as a parked car that was imported with its joints, stands as still as a
     *  static mesh. */
    bool IsAnimated(const UPrimitiveComponent& Prim)
    {
        const USkinnedMeshComponent* const Skinned = Cast<USkinnedMeshComponent>(&Prim);
        if (!Skinned) { return false; }
        const USkeletalMeshComponent* const Skeletal = Cast<USkeletalMeshComponent>(Skinned);
        return !Skeletal || Skeletal->GetAnimInstance() || Skeletal->IsSimulatingPhysics() || Skeletal->LeaderPoseComponent.IsValid();
    }

    FVector SunTowardNow(const UThermalWorldSubsystem& Subsystem)
    {
        const UThermalObjectComponent* const Sun = Subsystem.FindDirectionalSource();
        return Sun ? Sun->GetEffectiveDirectionOrPosition().GetSafeNormal() : FVector(0.0, 0.0, -1.0);
    }
}

void URsThermalShadowHistory::Follow(const UThermalWorldSubsystem& Subsystem,
    const TMap<TObjectKey<UPrimitiveComponent>, TWeakObjectPtr<UPrimitiveComponent>>& Components)
{
    const double Now_s = Subsystem.GetThermalSeconds();
    const float NowHour = Subsystem.GetTimeOfDayHours();
    const bool bFirst = Followed.IsEmpty() && Maps.IsEmpty();
    // Under an outside owner whose physics runs on world seconds the hour and the seconds are two clocks: compared since the
    // last settled moment they would always part. NOTE: compared since the last capture there, so small steps of the hour are
    // not added up in that mode, and an hour the owner sets back or on by less than a minute a capture goes unnoticed.
    const bool bTwoClocks = Subsystem.GetTimeSource()
                            && Subsystem.GetOwnerPhysicsClock() == EThermalOwnerPhysicsClock::WorldSeconds;
    if (!bAssume && !RS::Thermal::ShadowMemory::ClockRan(Now_s - Seconds, Now_s - (bTwoClocks ? Seconds : LastTaken_s),
                                                         static_cast<double>(NowHour) - (bTwoClocks ? Hour : LastTakenHour)))
    {
        bAssume = true;
        AssumeReason = TEXT("the clock was set, solved or marched");
    }
    const FVector SunNow = SunTowardNow(Subsystem);
    if (!bAssume && Now_s == Seconds && !SunNow.Equals(SunSeen, 0.01))
    {
        bAssume = true;
        AssumeReason = TEXT("the sun was turned while the clock stood still");
    }
    if (bAssume || Now_s != Seconds) { SunSeen = SunNow; }   // kept while the clock stands: small turns add up
    // The past is assumed from what stands here now, wherever it came from.
    if (bAssume)
    {
        for (TPair<TObjectKey<UPrimitiveComponent>, FFollowed>& Pair : Followed)
        {
            Pair.Value.LastMoved_s = -DBL_MAX;
            Pair.Value.bMovedSinceMap = false;
        }
    }
    Seconds = Now_s;
    Hour = NowHour;

    // NOTE: a step of a hundredth of a radian or a centimetre is no move: a body at rest in the physics scene trembles.
    // The transform is kept at the last move, so a slow one adds up to a move.
    const bool bAssumeNow = bAssume;
    for (const TPair<TObjectKey<UPrimitiveComponent>, TWeakObjectPtr<UPrimitiveComponent>>& Pair : Components)
    {
        const UPrimitiveComponent* const Prim = Pair.Value.Get();
        if (!Prim) { continue; }
        // One that is not drawn stands nowhere, wherever it goes (a sensor's own proxy mesh, a hidden actor's car); shown
        // again, it arrives.
        const AActor* const Owner = Prim->GetOwner();
        const bool bShown = Prim->IsVisible() && !(Owner && Owner->IsHidden());
        const bool bAnimated = bShown && IsAnimated(*Prim);
        FFollowed* Entry = Followed.Find(Pair.Key);
        // Known already: followed on, whatever it is now. An animated mesh of static mobility that is hidden has left.
        if (!Entry && !bAnimated && Prim->Mobility != EComponentMobility::Movable) { continue; }
        const FTransform Pose = bShown ? Prim->GetComponentTransform()
                                       : FTransform(FQuat::Identity, FVector::ZeroVector, FVector::ZeroVector);
        const bool bNew = !Entry && bShown;   // it arrives
        if (!Entry)
        {
            Entry = &Followed.Add(Pair.Key);
            Entry->Transform = Pose;
        }
        if (Entry->bAnimated != bAnimated) { Entry->bAnimated = bAnimated; ++SceneChanges; }
        const bool bMoved = !bNew
            && (!Pose.GetTranslation().Equals(Entry->Transform.GetTranslation(), 1.0)
                || Pose.GetRotation().AngularDistance(Entry->Transform.GetRotation()) > 0.01
                || !Pose.GetScale3D().Equals(Entry->Transform.GetScale3D(), 1.0e-3));
        if (bNew || bMoved)
        {
            ++SceneChanges;
            Entry->Transform = Pose;
        }
        if (bAssumeNow)
        {
            // In the present an assumed past is made of, one thing tells a passing object from a parked one: its speed.
            if (bShown && (Prim->GetComponentVelocity().SizeSquared() > 1.0
                           || (Owner && Owner->GetVelocity().SizeSquared() > 1.0)))
            {
                Entry->LastMoved_s = Now_s;
                Entry->bMovedSinceMap = true;
            }
        }
        else if (bNew || bMoved)
        {
            // Taken for parked when the past was assumed, and seen to move right after: it was passing, so the assumed
            // maps hold a shadow that never lay there. They are made again without it.
            if (!bNew && !bAnimated && Entry->LastMoved_s == -DBL_MAX
                && Now_s - Assumed_s <= RS::Thermal::ShadowMemory::MapInterval_s)
            {
                bAssume = true;
                AssumeReason = TEXT("an object taken for parked moved");
            }
            Entry->LastMoved_s = Now_s;
            Entry->bMovedSinceMap = true;
        }
    }
    for (auto It = Followed.CreateIterator(); It; ++It)
    {
        if (!Components.Contains(It.Key()) || !It.Key().ResolveObjectPtr())
        {
            It.RemoveCurrent();
            ++SceneChanges;
        }
    }
    if (Components.Num() != NumComponents)
    {
        NumComponents = Components.Num();
        SceneChanges += bFirst ? 0 : 1;
    }
}

bool URsThermalShadowHistory::IsLive(const FThermalPastMap& Map, const FVector& SunToward) const
{
    return Map.NumHidden == 0 && Map.Scene == SceneChanges && Map.SunToward.Equals(SunToward, 1.0e-6);
}

bool URsThermalShadowHistory::IsMovedReceiver(const UPrimitiveComponent& Component) const
{
    const FFollowed* const Entry = Followed.Find(&Component);
    return Entry && (Entry->bAnimated || (Entry->LastMoved_s > -DBL_MAX
                                         && (Maps.IsEmpty() || Entry->LastMoved_s >= Maps.Last().Seconds)));
}

bool URsThermalShadowHistory::IsHiddenFromNewMap(const UPrimitiveComponent& Component) const
{
    const FFollowed* const Entry = Followed.Find(&Component);
    return Entry && (Entry->bAnimated || Entry->bMovedSinceMap);
}

void URsThermalShadowHistory::Keep(UThermalWorldSubsystem& Subsystem, const USceneCaptureComponent2D& SensorView,
                                   const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags)
{
    using namespace RS::Thermal::ShadowMemory;
    if (!EnsureAtlas()) { return; }
    const FVector Focus = Subsystem.FindSunShadowFocus(&SensorView);
    if (bAssume)
    {
        AssumePast(Subsystem, Focus, AdjustShowFlags);
        return;
    }
    // Due by the newest map's own age. NOTE: not by the time since the past was assumed: the newest assumed map is 5 minutes
    // old already, the next one would come at 10, and a moving thing's shadow would deepen by a quarter until then.
    if (Seconds > LastTaken_s && Seconds - Maps[0].Seconds >= MapInterval_s)
    {
        FThermalPastMap Map;
        Map.Id = NextId++;
        Map.Seconds = Seconds;
        Map.SunToward = SunTowardNow(Subsystem);
        Maps.Insert(Map, 0);
        while (Maps.Num() > MaxPastMaps)
        {
            TArray<double, TInlineAllocator<MaxPastMaps + 1>> Ages;
            for (const FThermalPastMap& M : Maps) { Ages.Add(Seconds - M.Seconds); }
            Maps.RemoveAt(MapToDrop(Ages));
        }
        RenderMap(Subsystem, Focus, HiddenFromNewMap(Subsystem.GetWorld()), AdjustShowFlags, Maps[0]);
        NoteSettled();
        // What moves from here on has moved since this map.
        for (TPair<TObjectKey<UPrimitiveComponent>, FFollowed>& Pair : Followed) { Pair.Value.bMovedSinceMap = false; }
        return;
    }
    // The view has left a map's footprint: that map is made again around it, of the geometry that stands there now (the
    // past of this place was not seen), the newest first and one per frame.
    if (RenderedFrame == GFrameCounter) { return; }
    for (FThermalPastMap& Map : Maps)
    {
        const FVector Off = Focus - Map.Center;
        const double Aside = (Off - Map.Forward * FVector::DotProduct(Off, Map.Forward)).Size();
        if (Map.Slot < 0 || Aside <= 0.25 * UThermalWorldSubsystem::SunShadowOrthoWidth) { continue; }
        RenderMap(Subsystem, Focus, HiddenFromNewMap(Subsystem.GetWorld()), AdjustShowFlags, Map);
        RenderedFrame = GFrameCounter;
        return;
    }
}

void URsThermalShadowHistory::AssumePast(UThermalWorldSubsystem& Subsystem, const FVector& Focus,
    const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags)
{
    using namespace RS::Thermal::ShadowMemory;
    // A sun without a path is taken to have stood where it stands.
    const FVector SunNow = SunTowardNow(Subsystem);
    const URsSunDriverComponent* const Path = FindSunPath(Subsystem);
    const FHidden Hidden = HiddenFromNewMap(Subsystem.GetWorld());
    Maps.Reset();
    for (int32 k = 1; k < MaxMaps; ++k)
    {
        FThermalPastMap& Map = Maps.AddDefaulted_GetRef();
        Map.Id = NextId++;
        Map.Seconds = Seconds - MapAges_min[k] * 60.0;
        Map.SunToward = Path ? SunTowardAgo(*Path, MapAges_min[k] * 60.0) : SunNow;
        RenderMap(Subsystem, Focus, Hidden, AdjustShowFlags, Map);
    }
    // NOTE: the marks of what moves stay (FFollowed::bMovedSinceMap). The next map comes with the clock's next step, and a
    // car that has just begun to drive off is within a centimetre of its place by then: that map would hold its shadow.
    NoteSettled();
    Assumed_s = Seconds;
    bAssume = false;
    const FString Said = FString::Printf(
        TEXT("Shadow memory: the last %.1f h are ASSUMED (%s): the geometry that stands here now, along %s. Shadows that ")
        TEXT("lay here in that time and are gone are not known."), MapAges_min[MaxMaps - 1] / 60.0, AssumeReason,
        Path ? TEXT("the sun driver's path") : TEXT("a sun that stood where it stands (no sun driver aims it)"));
    if (!bSaidAssumed) { UE_LOG(LogThermalWorld, Log, TEXT("%s"), *Said); }
    else               { UE_LOG(LogThermalWorld, Verbose, TEXT("%s"), *Said); }
    bSaidAssumed = true;
}

void URsThermalShadowHistory::NoteSettled()
{
    LastTaken_s = Seconds;
    LastTakenHour = Hour;
    RenderedFrame = GFrameCounter;
}

const URsSunDriverComponent* URsThermalShadowHistory::FindSunPath(const UThermalWorldSubsystem& Subsystem) const
{
    const URsSunDriverComponent* const Driver = Subsystem.FindSunDriver();
    return Driver && SunTowardNow(Subsystem).Equals(-Driver->RotationAtHour(Hour).Vector(), 0.01) ? Driver : nullptr;
}

FVector URsThermalShadowHistory::SunTowardAgo(const URsSunDriverComponent& Path, const double Ago_s) const
{
    const double H = FMath::Fmod(static_cast<double>(Hour) - Ago_s / 3600.0, 24.0);
    return -Path.RotationAtHour(static_cast<float>(H < 0.0 ? H + 24.0 : H)).Vector();
}

TArray<double, TInlineAllocator<24>> URsThermalShadowHistory::SunHeightsBefore(const UThermalWorldSubsystem& Subsystem,
                                                                               const FThermalPastMap& Map) const
{
    TArray<double, TInlineAllocator<24>> Heights;
    const URsSunDriverComponent* const Path = FindSunPath(Subsystem);
    for (int32 h = 0; h < 24; ++h)
    {
        Heights.Add(Path ? SunTowardAgo(*Path, Seconds - Map.Seconds + (h + 0.5) * 3600.0).Z : Map.SunToward.Z);
    }
    return Heights;
}

int32 URsThermalShadowHistory::FreeSlot() const
{
    int32 Slot = 0;
    while (Maps.ContainsByPredicate([Slot](const FThermalPastMap& M) { return M.Slot == Slot; })) { ++Slot; }
    check(Slot < TilesX * TilesY);
    return Slot;
}

URsThermalShadowHistory::FHidden URsThermalShadowHistory::HiddenFromNewMap(const UWorld* World) const
{
    FHidden Hidden;
    for (const TPair<TObjectKey<UPrimitiveComponent>, FFollowed>& Pair : Followed)
    {
        UPrimitiveComponent* const Prim = Pair.Key.ResolveObjectPtr();
        if (Prim && IsHiddenFromNewMap(*Prim)) { Hidden.Components.Add(Prim); }
    }
    Hidden.NumMoving = Hidden.Components.Num();
    // A movable thing that Follow does not know (marked not a surface, an effect) may be on its way too, and casts a shadow
    // where it is opaque. Not counted above: the live map, which draws it, goes on standing for the maps of a still scene.
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        It->ForEachComponent<UPrimitiveComponent>(false, [this, &Hidden](UPrimitiveComponent* Prim)
        {
            if (Prim->Mobility == EComponentMobility::Movable && !Followed.Contains(Prim)) { Hidden.Components.Add(Prim); }
        });
    }
    return Hidden;
}

void URsThermalShadowHistory::RenderMap(UThermalWorldSubsystem& Subsystem, const FVector& Focus, const FHidden& Hidden,
    const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags, FThermalPastMap& Map)
{
    Map.Center = Focus;
    Map.Scene = SceneChanges;
    Map.NumHidden = Hidden.NumMoving;
    if (!Map.HadSun()
        || !Subsystem.RenderSunDepth(Map.SunToward, Focus, Tile, Hidden.Components, AdjustShowFlags, Map.Right, Map.Up, Map.Forward))
    {
        Map.Slot = -1;
        return;
    }
    if (Map.Slot < 0) { Map.Slot = FreeSlot(); }
    FTextureRenderTargetResource* const From = Tile->GameThread_GetRenderTargetResource();
    FTextureRenderTargetResource* const To = Atlas->GameThread_GetRenderTargetResource();
    FRHICopyTextureInfo Info;
    Info.Size = FIntVector(TileTexels, TileTexels, 1);
    Info.DestPosition = FIntVector((Map.Slot % TilesX) * TileTexels, (Map.Slot / TilesX) * TileTexels, 0);
    ENQUEUE_RENDER_COMMAND(RsThermalPastShadowMap)([From, To, Info](FRHICommandListImmediate& RHICmdList)
    {
        FRHITexture* const Src = From ? From->GetRenderTargetTexture().GetReference() : nullptr;
        FRHITexture* const Dst = To ? To->GetRenderTargetTexture().GetReference() : nullptr;
        if (Src && Dst) { TransitionAndCopyTexture(RHICmdList, Src, Dst, Info); }
    });
}

bool URsThermalShadowHistory::HasAtlasFor(const UWorld& World)
{
    const UThermalWorldSubsystem* const Subsystem = World.GetSubsystem<UThermalWorldSubsystem>();
    const URsThermalShadowHistory* const Mine = Subsystem ? Subsystem->GetShadowHistory() : nullptr;
    if (Mine && Mine->AtlasState != 0) { return Mine->AtlasState > 0; }
    const UTextureRenderTarget2D* const Asset = LoadObject<UTextureRenderTarget2D>(nullptr, AtlasPath);
    return !GAtlasOwner.IsValid() && Asset && Asset->GetFormat() == PF_R32_FLOAT;
}

bool URsThermalShadowHistory::EnsureAtlas()
{
    if (AtlasState != 0) { return AtlasState > 0; }
    AtlasState = -1;
    if (URsThermalShadowHistory* const Owner = GAtlasOwner.Get(); Owner && Owner != this)
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("Shadow memory: another world of this process has it on, and there is one atlas: this world draws the ")
            TEXT("shadows of the instant."));
        return false;
    }
    Atlas = LoadObject<UTextureRenderTarget2D>(nullptr, AtlasPath);
    if (Atlas && Atlas->GetFormat() != PF_R32_FLOAT) { Atlas = nullptr; }   // refused before it is enlarged
    if (Atlas) { Atlas->ResizeTarget(TilesX * TileTexels, TilesY * TileTexels); }
    // NOTE: read back, never assumed, as the tables' sizes are (UThermalSensor::LoadBranchTables).
    if (!Atlas || Atlas->SizeX != TilesX * TileTexels || Atlas->SizeY != TilesY * TileTexels)
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("Shadow memory: the atlas '%s' is missing or not %d x %d R32F (run Content/Python/thermal_scene_build.py): ")
            TEXT("the shadows of the instant are drawn."), AtlasPath, TilesX * TileTexels, TilesY * TileTexels);
        Atlas = nullptr;
        return false;
    }
    Tile = NewObject<UTextureRenderTarget2D>(this);
    Tile->RenderTargetFormat = RTF_R32f;
    Tile->bAutoGenerateMips = false;
    Tile->InitAutoFormat(TileTexels, TileTexels);
    Tile->UpdateResourceImmediate(true);
    GAtlasOwner = this;
    AtlasState = 1;
    UE_LOG(LogThermalWorld, Log, TEXT("Shadow memory: on, %d past maps of %d x %d in an atlas of %.0f MB."),
        RS::Thermal::ShadowMemory::MaxPastMaps, TileTexels, TileTexels,
        4.0 * Atlas->SizeX * Atlas->SizeY / (1024.0 * 1024.0));
    return true;
}

void URsThermalShadowHistory::Release()
{
    if (Atlas && GAtlasOwner.Get() == this)
    {
        Atlas->ResizeTarget(TilesX, TilesY);
        GAtlasOwner.Reset();
    }
    if (Tile) { Tile->ReleaseResource(); }
    Atlas = nullptr;
    Tile = nullptr;
    AtlasState = 0;
    Maps.Reset();
}
