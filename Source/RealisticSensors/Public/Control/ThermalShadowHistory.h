// ThermalShadowHistory.h — the past sun shadow maps of a world (RS ADR-0059).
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

    /** The number of sensors that use this history, and which sensor's view it follows (null: none). */
    TArray<TWeakObjectPtr<const USceneCaptureComponent2D>> Users;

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
        /** Its shape moves (IsAnimated in the .cpp): a walking figure. */
        bool bAnimated = false;
    };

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
    FHidden HiddenFromNewMap(const UWorld* World) const;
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
    TMap<TObjectKey<UPrimitiveComponent>, FFollowed> Followed;
    uint32 NextId = 1;
    /** Counts every move, arrival and departure Follow saw. */
    uint32 SceneChanges = 0;
    int32 NumComponents = 0;
    /** The clock at the last Follow. */
    double Seconds = 0.0;
    float Hour = 0.0f;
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
