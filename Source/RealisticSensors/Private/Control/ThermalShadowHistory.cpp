// ThermalShadowHistory.cpp — see Control/ThermalShadowHistory.h.
#include "Control/ThermalShadowHistory.h"
#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldLog.h"
#include "Control/ThermalWorldSubsystem.h"

#include "CameraSensors/Segmentation/ThermalSensor.h"   // ForgetBranchTable
#include "Components/PrimitiveComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/TextureRenderTarget2D.h"
#include "EngineUtils.h"       // TActorIterator
#include "GameFramework/Actor.h"
#include "GlobalShader.h"
#include "Misc/App.h"
#include "PixelShaderUtils.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "ShaderParameterStruct.h"
#include "TextureResource.h"

/** Lays one shadow map into the thermal table. */
class FThermalShadowMapPackPS : public FGlobalShader
{
public:
    DECLARE_GLOBAL_SHADER(FThermalShadowMapPackPS);
    SHADER_USE_PARAMETER_STRUCT(FThermalShadowMapPackPS, FGlobalShader);
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, Map)
        SHADER_PARAMETER(FIntPoint, Corner)
        SHADER_PARAMETER(int32, CloseHoles)
        RENDER_TARGET_BINDING_SLOTS()
    END_SHADER_PARAMETER_STRUCT()
};
IMPLEMENT_GLOBAL_SHADER(FThermalShadowMapPackPS, "/RealisticSensors/Private/ThermalShadowHistory.usf", "PackPS", SF_Pixel);

namespace
{
    /** The history whose maps the table holds: the table is one asset of the plugin, so one world of the process has
     *  shadow memory, and cover from the rain, at a time. */
    TWeakObjectPtr<URsThermalShadowHistory> GRoomOwner;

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
    // NOTE: the gap counts from the last Keep: a sensor that only draws rain calls Follow too, and sees nothing for the past suns.
    if (!bAssume && !RS::Thermal::ShadowMemory::ClockRan(Now_s - LastKeep_s, Now_s - (bTwoClocks ? Seconds : LastTaken_s),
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
    // The past is assumed from what stands here now, wherever it came from. With no sensor that remembers suns bAssume waits for the
    // first, and nothing is assumed.
    const bool bSuns = Users.Num() > 0, bRain = RainUsers.Num() > 0;
    const bool bAssumeNow = bAssume && bSuns;
    if (bAssumeNow)
    {
        for (TPair<TObjectKey<UPrimitiveComponent>, FFollowed>& Pair : Followed)
        {
            Pair.Value.LastMoved_s = -DBL_MAX;
            Pair.Value.bMovedSinceMap = false;
        }
    }
    // Over a longer gap than the cover's own, or a clock that was set back, nobody saw when a thing that stands elsewhere got there.
    const bool bUnseen = Now_s - Seconds > CoverInterval_s || Now_s < Seconds;
    Seconds = Now_s;
    Hour = NowHour;

    // NOTE: a step of a hundredth of a radian or a centimetre is no move: a body at rest in the physics scene trembles.
    // The transform is kept at the last move, so a slow one adds up to a move.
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
        // In the present an assumed past is made of, one thing tells a passing object from a parked one: its speed. So it is with the
        // first cover from the rain, and after a time nobody saw.
        const bool bHasSpeed = (bAssumeNow || (bRain && (bJudgeCover || bUnseen))) && bShown
            && (Prim->GetComponentVelocity().SizeSquared() > 1.0 || (Owner && Owner->GetVelocity().SizeSquared() > 1.0));
        if (bRain) { FollowForCover(*Entry, bNew, bMoved, bHasSpeed || (bShown && bMoved && !bUnseen), bUnseen); }
        if (bAssumeNow)
        {
            if (bHasSpeed)
            {
                Entry->LastMoved_s = Now_s;
                Entry->bMovedSinceMap = true;
            }
        }
        else if (bNew || bMoved)
        {
            // Taken for parked when the past was assumed, and seen to move right after: it was passing, so the assumed
            // maps hold a shadow that never lay there. They are made again without it.
            if (bSuns && !bNew && !bAnimated && Entry->LastMoved_s == -DBL_MAX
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
    if (bRain) { bJudgeCover = false; }
}

void URsThermalShadowHistory::FollowForCover(FFollowed& Entry, const bool bNew, const bool bMoved, const bool bOnItsWay,
                                            const bool bUnseen)
{
    if (bJudgeCover)
    {
        Entry.bMovedSinceCover = bOnItsWay;
        Entry.MovedForCover_s = bOnItsWay ? Seconds : -DBL_MAX;
        return;
    }
    if (bUnseen)
    {
        // The cover that is there does not hold it, so the mark stays or comes. The next one does, unless it has speed.
        Entry.bMovedSinceCover |= bNew || bMoved || bOnItsWay;
        Entry.MovedForCover_s = bOnItsWay ? Seconds : -DBL_MAX;
        return;
    }
    if (!bNew && !bMoved) { return; }
    bCoverWrong |= !bNew && !Entry.bAnimated && !Entry.bMovedSinceCover && Seconds - CoverGuessed_s <= CoverInterval_s;
    Entry.bMovedSinceCover = true;
    Entry.MovedForCover_s = Seconds;
}

bool URsThermalShadowHistory::IsLive(const FThermalPastMap& Map, const FVector& SunToward) const
{
    return Map.NumHidden == 0 && Map.Scene == SceneChanges && Map.SunToward.Equals(SunToward, 1.0e-6);
}

bool URsThermalShadowHistory::IsMovedReceiver(const UPrimitiveComponent& Component) const
{
    const FFollowed* const Entry = Users.Num() > 0 ? Followed.Find(&Component) : nullptr;
    return Entry && (Entry->bAnimated || (Entry->LastMoved_s > -DBL_MAX
                                         && (Maps.IsEmpty() || Entry->LastMoved_s >= Maps.Last().Seconds)));
}

bool URsThermalShadowHistory::HasMovedSinceCover(const UPrimitiveComponent& Component) const
{
    const FFollowed* const Entry = RainUsers.Num() > 0 ? Followed.Find(&Component) : nullptr;
    return Entry && (Entry->bAnimated || Entry->bMovedSinceCover);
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
    LastKeep_s = Seconds;
    if (!EnsureRoom()) { return; }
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
        if (Map.Slot < 0 || !IsOutside(Map, Focus)) { continue; }
        RenderMap(Subsystem, Focus, HiddenFromNewMap(Subsystem.GetWorld()), AdjustShowFlags, Map);
        RenderedFrame = GFrameCounter;
        return;
    }
}

bool URsThermalShadowHistory::IsOutside(const FThermalPastMap& Map, const FVector& Focus)
{
    const FVector Off = Focus - Map.Center;
    return (Off - Map.Forward * FVector::DotProduct(Off, Map.Forward)).Size() > 0.25 * UThermalWorldSubsystem::SunShadowOrthoWidth;
}

void URsThermalShadowHistory::KeepCover(UThermalWorldSubsystem& Subsystem, const USceneCaptureComponent2D& SensorView,
                                        const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags)
{
    if (!EnsureRoom()) { return; }
    const FVector Focus = Subsystem.FindSunShadowFocus(&SensorView);
    const bool bFirst = !Cover.IsSet();
    const bool bWetting = Subsystem.IsWettingLevels();
    const bool bDue = !bFirst && bWetting && (Seconds < Cover->Seconds || Seconds - Cover->Seconds >= CoverInterval_s);
    // NOTE: out of the footprint it is drawn again after the rain too, of what stands there now: without it a bridge the view comes to
    // later would be wet underneath. The dry patches of cars that have gone are lost with the old footprint.
    // NOTE: a wrong first one is drawn again in the dry too, or a car that drove through the first picture after a shower would leave a
    // dry patch for good. The price: one that stood through the rain and leaves within CoverInterval_s of that picture leaves none.
    if (!bFirst && !bDue && !bCoverWrong && !IsOutside(*Cover, Focus)) { return; }

    // What has stood for as long as a map lasts is parked, however long ago it moved: a shower after a dry day finds it there.
    if (bDue)
    {
        for (TPair<TObjectKey<UPrimitiveComponent>, FFollowed>& Pair : Followed)
        {
            Pair.Value.bMovedSinceCover &= Seconds - Pair.Value.MovedForCover_s <= CoverInterval_s;
        }
    }
    FThermalPastMap Map;
    Map.Id = NextId++;
    Map.Seconds = bFirst || bDue ? Seconds : Cover->Seconds;   // drawn again out of turn: the next one is due when it was
    Map.SunToward = FVector::UpVector;   // rain falls straight down
    Map.Slot = CoverSlot;
    RenderMap(Subsystem, Focus, HiddenFromNewMap(Subsystem.GetWorld(), /*bCover=*/true), AdjustShowFlags, Map);
    Cover = Map;
    bCoverWrong = false;
    if (bFirst) { CoverGuessed_s = Seconds; }
    if (!bDue) { return; }   // what moves keeps its mark, as after an assumed past
    CoverGuessed_s = -DBL_MAX;
    for (TPair<TObjectKey<UPrimitiveComponent>, FFollowed>& Pair : Followed) { Pair.Value.bMovedSinceCover = false; }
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
    check(Slot < CoverSlot);
    return Slot;
}

URsThermalShadowHistory::FHidden URsThermalShadowHistory::HiddenFromNewMap(const UWorld* World, const bool bCover) const
{
    FHidden Hidden;
    for (const TPair<TObjectKey<UPrimitiveComponent>, FFollowed>& Pair : Followed)
    {
        UPrimitiveComponent* const Prim = Pair.Key.ResolveObjectPtr();
        if (Prim && (bCover ? HasMovedSinceCover(*Prim) : IsHiddenFromNewMap(*Prim))) { Hidden.Components.Add(Prim); }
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
    if (!FApp::CanEverRender()) { return; }   // -nullrhi has no shaders to lay it with
    FTextureRenderTargetResource* const From = Tile->GameThread_GetRenderTargetResource();
    FTextureRenderTargetResource* const To = Table->GameThread_GetRenderTargetResource();
    const FIntPoint Size(TileTexels / 4, TileTexels);
    const FIntPoint Corner(RS::Thermal::Branch::TableColumns + Map.Slot % TilesX * Size.X, Map.Slot / TilesX * Size.Y);
    const int32 CloseHoles = Map.Slot == CoverSlot ? 1 : 0;   // the rain's: see the shader
    ENQUEUE_RENDER_COMMAND(RsThermalPastShadowMap)([From, To, Corner, Size, CloseHoles](FRHICommandListImmediate& RHICmdList)
    {
        if (!From || !To) { return; }
        // The table was just made wider: the clear it owes is done now, not by the next scene render, over what is laid here.
        To->FlushDeferredResourceUpdate(RHICmdList);
        FRHITexture* const Src = From->GetRenderTargetTexture().GetReference();
        FRHITexture* const Dst = To->GetRenderTargetTexture().GetReference();
        if (!Src || !Dst) { return; }
        FRDGBuilder GraphBuilder(RHICmdList, RDG_EVENT_NAME("RsThermalPastShadowMap"));
        const FGlobalShaderMap* const Shaders = GetGlobalShaderMap(GMaxRHIFeatureLevel);
        FThermalShadowMapPackPS::FParameters* const P = GraphBuilder.AllocParameters<FThermalShadowMapPackPS::FParameters>();
        P->Map = RegisterExternalTexture(GraphBuilder, Src, TEXT("RsThermalPastShadowMap"));
        P->Corner = Corner;
        P->CloseHoles = CloseHoles;
        P->RenderTargets[0] = FRenderTargetBinding(RegisterExternalTexture(GraphBuilder, Dst, TEXT("RsThermalTable")), ERenderTargetLoadAction::ELoad);
        FPixelShaderUtils::AddFullscreenPass(GraphBuilder, Shaders, RDG_EVENT_NAME("Pack"), TShaderMapRef<FThermalShadowMapPackPS>(Shaders), P,
            FIntRect(Corner, Corner + Size));
        GraphBuilder.Execute();
    });
}

bool URsThermalShadowHistory::HasRoomFor(const UWorld& World)
{
    const UThermalWorldSubsystem* const Subsystem = World.GetSubsystem<UThermalWorldSubsystem>();
    const URsThermalShadowHistory* const Mine = Subsystem ? Subsystem->GetShadowHistory() : nullptr;
    if (Mine && Mine->RoomState != 0) { return Mine->RoomState > 0; }
    const UTextureRenderTarget2D* const Asset = LoadObject<UTextureRenderTarget2D>(nullptr, RS::Thermal::Branch::ValuesPath);
    return !GRoomOwner.IsValid() && Asset && Asset->GetFormat() == PF_A32B32G32R32F;
}

bool URsThermalShadowHistory::EnsureRoom()
{
    using namespace RS::Thermal::Branch;
    if (RoomState != 0) { return RoomState > 0; }
    RoomState = -1;
    if (URsThermalShadowHistory* const Owner = GRoomOwner.Get(); Owner && Owner != this)
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("Shadow memory: another world of this process holds the thermal table's maps, and there is room for one world's: this ")
            TEXT("world draws the shadows of the instant, and rain wets everything under the sky, roofed or not."));
        return false;
    }
    Table = LoadObject<UTextureRenderTarget2D>(nullptr, ValuesPath);
    if (Table && (Table->GetFormat() != PF_A32B32G32R32F || Table->SizeX != TableColumns || Table->SizeY != TableRows)) { Table = nullptr; }   // refused before it is enlarged
    if (Table) { Table->ResizeTarget(WideColumns, TableRows); }
    // NOTE: read back, never assumed, as the table's own size is (UThermalSensor::LoadBranchTables).
    if (!Table || Table->SizeX != WideColumns || Table->SizeY != TableRows)
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("Shadow memory: the table '%s' is missing, not %d x %d RGBA32F or cannot be made %d wide (run Content/Python/thermal_scene_build.py): ")
            TEXT("the shadows of the instant are drawn, and rain wets everything under the sky, roofed or not."), ValuesPath, TableColumns, TableRows, WideColumns);
        Table = nullptr;
        return false;
    }
    UThermalSensor::ForgetBranchTable();
    Tile = NewObject<UTextureRenderTarget2D>(this);
    Tile->RenderTargetFormat = RTF_R32f;
    Tile->bAutoGenerateMips = false;
    Tile->InitAutoFormat(TileTexels, TileTexels);
    Tile->UpdateResourceImmediate(true);
    GRoomOwner = this;
    RoomState = 1;
    UE_LOG(LogThermalWorld, Log, TEXT("Shadow memory: room for %d past suns and one cover from the rain, maps of %d x %d, in %.0f MB more of the thermal table."),
        RS::Thermal::ShadowMemory::MaxPastMaps, TileTexels, TileTexels,
        16.0 * (WideColumns - TableColumns) * TableRows / (1024.0 * 1024.0));
    return true;
}

void URsThermalShadowHistory::ForgetSuns()
{
    Maps.Reset();
    bAssume = true;
    AssumeReason = TEXT("the first capture with shadow memory");
}

void URsThermalShadowHistory::ForgetCover()
{
    Cover.Reset();
    CoverGuessed_s = -DBL_MAX;
    bCoverWrong = false;
    bJudgeCover = true;
}

void URsThermalShadowHistory::Release()
{
    if (Table && GRoomOwner.Get() == this)
    {
        Table->ResizeTarget(RS::Thermal::Branch::TableColumns, RS::Thermal::Branch::TableRows);
        UThermalSensor::ForgetBranchTable();
        GRoomOwner.Reset();
    }
    if (Tile) { Tile->ReleaseResource(); }
    Table = nullptr;
    Tile = nullptr;
    RoomState = 0;
    Maps.Reset();
    ForgetCover();
}
