// ThermalShadowHistory.h — the past sun shadow maps of a world (RS ADR-0059), and its map of what the rain does not reach (RS
// ADR-0066): who holds the room for them in the thermal table.
#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "UObject/ObjectKey.h"
#include "Thermal/ThermalBranchTable.h"
#include "Thermal/ThermalShadowMemory.h"
#include "ThermalShadowHistory.generated.h"

class UPrimitiveComponent;
class URsSunDriverComponent;
class USceneCaptureComponent2D;
class UTextureRenderTarget2D;
class UThermalWorldSubsystem;
struct FEngineShowFlags;

/** One kept time of the past: where the sun stood, and the shadow map rendered for it. */
struct FThermalPastMap
{
    /** Its number in the history, never used twice: what a sensor remembers of a kept time, it remembers under this. */
    uint32 Id = 0;
    /** Its time on the thermal clock (UThermalWorldSubsystem::GetThermalSeconds), s; an assumed one may lie before 0. */
    double Seconds = 0.0;
    /** The unit vector toward the sun at that time. */
    FVector SunToward = FVector::UpVector;
    /** Its square of the table, 0 to MaxPastMaps - 1; -1 = nothing is rendered: the sun was down (HadSun), or the capture
     *  could not be made. */
    int32 Slot = -1;
    /** Its footprint's middle and axes: the shadow capture's own, as the live map's (RenderSunShadowDepthForView). */
    FVector Center = FVector::ZeroVector, Right = FVector::RightVector, Up = FVector::UpVector, Forward = FVector::ForwardVector;
    /** Did the sun stand high enough for a shadow map?
     *  @return False at night and in the first and last two minutes of a day. */
    bool HadSun() const { return SunToward.Z > 0.01; }   // RenderSunShadowDepthForView's limit
    /** The history's scene count (SceneChanges) when the map was rendered, and how many moving objects were left out. */
    uint32 Scene = 0;
    int32 NumHidden = 0;
};

/**
 * The past shadow maps of one world, shared by its thermal sensors that have FThermalConfig::bShadowMemory on (RS
 * ADR-0059). It lives from the first such sensor's first capture to the last one's end (UThermalWorldSubsystem::
 * JoinShadowHistory, LeaveShadowHistory), and holds at most ShadowMemory::MaxPastMaps maps, in the thermal
 * table's own texture (RS::Thermal::Branch::ValuesPath), behind its index.
 *
 * A capture calls Follow, then (after the live map is rendered) Keep. While the simulated clock runs, a new map of the
 * present is taken every ShadowMemory::MapInterval_s and the older ones are thinned out. Where the clock was set, solved
 * or marched, or at the first capture, the past was not seen: it is ASSUMED, the present geometry along the sun's own
 * path, and the log says so.
 */
UCLASS()
class REALISTICSENSORS_API URsThermalShadowHistory : public UObject
{
    GENERATED_BODY()

public:
    /** Squares along x and y, and one square's side in texels. Four texels side by side lie in the four channels of one
     *  of the table (ThermalShadowHistory.usf), so a square is TileTexels / 4 of its columns wide; TilesY of them fill its
     *  height. The table is that much wider while a history lives, and as wide as it was after. */
    static constexpr int32 TilesX = 3;
    static constexpr int32 TilesY = 4;
    static constexpr int32 TileTexels = 1024;
    /** The table's width with the squares in it. */
    static constexpr int32 WideColumns = RS::Thermal::Branch::TableColumns + TilesX * TileTexels / 4;
    static_assert(TilesY * TileTexels == RS::Thermal::Branch::TableRows);
    /** The rain cover's square: the one behind the past suns'. */
    static constexpr int32 CoverSlot = RS::Thermal::Branch::MaxSuns - 1;
    static_assert(CoverSlot == RS::Thermal::ShadowMemory::MaxPastMaps && CoverSlot < TilesX * TilesY);
    /** While something is wetted, the rain cover is drawn again after this much simulated time, s. */
    static constexpr double CoverInterval_s = 300.0;

    /**
     * Look at the clock and at what moved since the last capture. Call it once per capture, before the objects' marks
     * (IsMovedReceiver) and Keep are asked.
     * @param Subsystem   The world's thermal subsystem: the clock.
     * @param Components  The world's components, those of material mode's rows.
     */
    void Follow(const UThermalWorldSubsystem& Subsystem,
                const TMap<TObjectKey<UPrimitiveComponent>, TWeakObjectPtr<UPrimitiveComponent>>& Components);

    /**
     * Bring the kept maps up to this capture: the whole past when it has to be assumed, else a new map when one is due,
     * else one map whose footprint the view has left. Renders with the subsystem's own sun shadow capture.
     * @param Subsystem        The world's thermal subsystem.
     * @param SensorView       The sensor whose view the footprint follows (the first of the history's sensors).
     * @param AdjustShowFlags  The show flags of the live map's render.
     */
    void Keep(UThermalWorldSubsystem& Subsystem, const USceneCaptureComponent2D& SensorView,
              const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags);

    /**
     * Bring the rain cover up to this capture (RS ADR-0066): the scene's depth straight from above, without what moves. It is drawn
     * the first time, then every CoverInterval_s while something is wetted, and where the view has left its footprint; after the rain
     * it stays as it is, so the dry patch under a car parked through the shower is still there when the car has gone. The first one is
     * drawn again at once when something it took for parked moves within CoverInterval_s.
     * @param Subsystem        The world's thermal subsystem: the clock, whether any level is being wetted, the depth render.
     * @param SensorView       The sensor whose view the footprint follows (the first of RainUsers).
     * @param AdjustShowFlags  As for Keep.
     */
    void KeepCover(UThermalWorldSubsystem& Subsystem, const USceneCaptureComponent2D& SensorView,
                   const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags);

    /** The rain cover.
     *  @return Its map (SunToward is straight up); null while there is none: then the rain reaches everything under the sky. */
    const FThermalPastMap* GetCover() const { return Cover.IsSet() && Cover->Slot >= 0 ? &Cover.GetValue() : nullptr; }

    /**
     * Did this object move since the rain cover was drawn (or is it an animated one)? The cover does not hold it, and says nothing of
     * where it stands: it is wetted by which way it faces alone.
     * @param Component  A component of the last Follow.
     * @return True for a surface that must not ask the cover; false without a rain user.
     */
    bool HasMovedSinceCover(const UPrimitiveComponent& Component) const;

    /** The kept past maps, the newest first.
     *  @return At most ShadowMemory::MaxPastMaps of them. */
    const TArray<FThermalPastMap>& GetMaps() const { return Maps; }

    /**
     * May this map be read from the live one? True when the sun stands where it stood, and nothing has moved, come or
     * gone, or was hidden from it: the two show the same shadows, and the live one is finer.
     * @param Map        One of GetMaps.
     * @param SunToward  The unit vector toward the sun now.
     * @return True when its weight can go to the live map.
     */
    bool IsLive(const FThermalPastMap& Map, const FVector& SunToward) const;

    /**
     * The sun's height (the sine of its elevation) in each of the 24 hours before a map, at the hour's middle, the latest
     * first: along the sun driver's path, or the map's own height where no driver aims the sun.
     * @param Subsystem  The world's thermal subsystem.
     * @param Map        One of GetMaps: the oldest.
     * @return 24 heights; 0 or below = the sun was down.
     */
    TArray<double, TInlineAllocator<24>> SunHeightsBefore(const UThermalWorldSubsystem& Subsystem, const FThermalPastMap& Map) const;

    /**
     * Did this object move within the time the history covers (or is it an animated one, whose shape moves)? The past maps
     * say nothing about such a surface: a point of it was elsewhere then, so it takes the sun of this instant alone.
     * @param Component  A component of the last Follow.
     * @return True for a surface without memory.
     */
    bool IsMovedReceiver(const UPrimitiveComponent& Component) const;

    /** Would a map taken of the present hide this object: did it move since the last map was taken, or is it animated?
     *  An assumed past counts as no map here: what moved when it was assumed stays out of the map after it too.
     *  @param Component  A component of the last Follow.
     *  @return True when its shadow stays out of a new map. */
    bool IsHiddenFromNewMap(const UPrimitiveComponent& Component) const;

    /** Is there room for this world's maps: the table is there in its format, and no other world of the process holds maps in it? What
     *  sensor_config.json goes by, before the first capture has asked.
     *  @param World  The world of the sensor that asks.
     *  @return False when shadow memory would draw the shadows of the instant. */
    static bool HasRoomFor(const UWorld& World);

    /** The sensors that remember past suns, and those that draw wet surfaces: either keeps the room. The first of each is the one
     *  whose view its maps follow. */
    TArray<TWeakObjectPtr<const USceneCaptureComponent2D>> Users, RainUsers;

    /** Drop the past suns: the last of Users has left, and the room stays for the rain. The next one assumes its past anew. */
    void ForgetSuns();
    /** Drop the rain cover: the last of RainUsers has left. The next one starts with a new one. */
    void ForgetCover();
    /** Give the room back (the table's width, and the claim on it). Called when the last sensor leaves and when the world ends. */
    void Release();

private:
    /** What is known of one movable component. */
    struct FFollowed
    {
        FTransform Transform;
        /** The thermal time it was last seen to move, s; lowest = never since the past was last assumed. */
        double LastMoved_s = -DBL_MAX;
        /** Seen to move (or to arrive) since the last map of a present was taken; an assumed past is none. */
        bool bMovedSinceMap = false;
        /** Seen to move (or to arrive) since the rain cover was last due and drawn. Of its own, for the past suns' forget at every
         *  clock that is set. */
        bool bMovedSinceCover = false;
        /** When that was, s: a map that is due leaves out what moved within CoverInterval_s. Lowest = never, or in a time nobody saw. */
        double MovedForCover_s = -DBL_MAX;
        /** Its shape moves (IsAnimated in the .cpp): a walking figure. */
        bool bAnimated = false;
    };

    /** Mark one component for the rain cover, at the clock of this Follow.
     *  @param Entry       What is known of it.
     *  @param bNew       It arrived.
     *  @param bMoved     It stands elsewhere than at the last Follow, or it was hidden or shown.
     *  @param bOnItsWay  It passes: it says it has speed, or it was seen to move.
     *  @param bUnseen    More than CoverInterval_s passed since the last Follow, or the clock was set back: where it stands now, it
     *                    may have stood for long. */
    void FollowForCover(FFollowed& Entry, bool bNew, bool bMoved, bool bOnItsWay, bool bUnseen);
    /** Take the room: load the table, claim it for this world's maps, make it as wide as they need. */
    bool EnsureRoom();
    /** The past from the present geometry along the sun's own path, all maps at once. */
    void AssumePast(UThermalWorldSubsystem& Subsystem, const FVector& Focus,
                    const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags);
    /** What is left out of a new map. */
    struct FHidden
    {
        TArray<TWeakObjectPtr<UPrimitiveComponent>> Components;
        /** The first of them: what moves (IsHiddenFromNewMap). The rest is movable and not followed. */
        int32 NumMoving = 0;
    };
    /** @param bCover  For the rain cover: what moved since that was drawn, instead of since the last map of a sun. */
    FHidden HiddenFromNewMap(const UWorld* World, bool bCover = false) const;
    /** Has the view left a map's footprint: does it look at a point more than a quarter of the width off its middle? */
    static bool IsOutside(const FThermalPastMap& Map, const FVector& Focus);
    /** Render one map of the present geometry with the sun of its time, around a focus, into its square. */
    void RenderMap(UThermalWorldSubsystem& Subsystem, const FVector& Focus, const FHidden& Hidden,
                   const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags, FThermalPastMap& Map);
    /** A map was just taken, or the past assumed: the clock is compared with this moment from here on. */
    void NoteSettled();
    /** The sun driver, if it is what aims the sun: its place for this hour is where the sun stands. Null for a sun that
     *  something else turns, or that stands still: it has no path to read. */
    const URsSunDriverComponent* FindSunPath(const UThermalWorldSubsystem& Subsystem) const;
    /** Toward the sun on a driver's path, some seconds before now. */
    FVector SunTowardAgo(const URsSunDriverComponent& Path, double Ago_s) const;
    /** A square no kept map holds. */
    int32 FreeSlot() const;

    TArray<FThermalPastMap> Maps;
    /** The map from above. Its Slot is CoverSlot, or -1 where it could not be rendered. */
    TOptional<FThermalPastMap> Cover;
    /** Nothing is known yet of what moves under the rain: Follow goes by speed. */
    bool bJudgeCover = true;
    /** When the first cover was drawn, with what moves told by speed alone, s; lowest once one was drawn by what was seen to move. */
    double CoverGuessed_s = -DBL_MAX;
    /** Set by Follow: something the first cover took for parked was passing. */
    bool bCoverWrong = false;
    TMap<TObjectKey<UPrimitiveComponent>, FFollowed> Followed;
    uint32 NextId = 1;
    /** Counts every move, arrival and departure Follow saw. */
    uint32 SceneChanges = 0;
    int32 NumComponents = 0;
    /** The clock at the last Follow. */
    double Seconds = 0.0;
    float Hour = 0.0f;
    /** The clock at the last Keep, s: what the past suns have seen of it. */
    double LastKeep_s = 0.0;
    /** Toward the sun when the clock last ran, or the past was assumed. */
    FVector SunSeen = FVector::ZeroVector;
    /** The clock when the last map was taken, or the past assumed; and when the past was last assumed, s. */
    double LastTaken_s = 0.0, Assumed_s = 0.0;
    float LastTakenHour = 0.0f;
    /** Set by Follow: Keep has to assume the past. */
    bool bAssume = true;
    /** Why, for the log. */
    const TCHAR* AssumeReason = TEXT("the first capture with shadow memory");
    bool bSaidAssumed = false;
    /** The frame the last single map was rendered in: one per frame. */
    uint64 RenderedFrame = MAX_uint64;
    /** 1 = usable, 0 = not asked yet, -1 = refused (said once). */
    int32 RoomState = 0;

    /** The thermal table, which holds the past maps' squares; null while this world has no room in it. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> Table;
    /** One square, which the shadow capture renders into before it is laid into the table. */
    UPROPERTY(Transient)
    TObjectPtr<UTextureRenderTarget2D> Tile;
};
