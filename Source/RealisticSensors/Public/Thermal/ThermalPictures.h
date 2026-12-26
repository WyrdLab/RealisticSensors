// ThermalPictures.h — the picture sheet: the outlines of warm spots that are pictures (EThermalUseShape::Picture).
//
// The thermal side of a scene material (ThermalSide.ush) cannot be handed a texture for each spot, so every picture in use
// is drawn into a tile of one sheet, /RealisticSensors/Rendering/RT_ThermalPictures: 64 tiles of 256 x 256, one 8-bit
// channel, with mips down to 8 x 8 a tile. A tile's corner is a multiple of its size at every one of those mips, so a mip
// made of 2 x 2 boxes holds nothing of the tile beside it.
//
// The sheet is shared by every sensor of the process, as the tables are: a sensor asks for the tiles its spots need before
// its capture and queues what has to be drawn before its render, so a tile that another sensor's capture took in between
// is simply drawn again.
//
// The sheet holds the textures it was drawn from, so that a new one is never taken for an old one. When the last sensor
// that draws pictures stops (SetUsesPictures), the sheet forgets them all.
#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtrTemplates.h"

class FTextureResource;
class UTexture;
class UTextureRenderTarget2D;

namespace RS::Thermal::Pictures
{
    /** The side of a tile, texels. */
    inline constexpr int32 TileTexels = 256;
    /** Tiles in a row of the sheet, and rows. */
    inline constexpr int32 TilesX = 8;
    inline constexpr int32 NumTiles = TilesX * TilesX;
    inline constexpr int32 SheetTexels = TilesX * TileTexels;
    /** The mips the shader reads: the last has 8 x 8 texels a tile. */
    inline constexpr int32 NumMips = 6;
    /** How many captures, of all sensors, a picture may take to be ready before that is worth a Warning (ENoTile::StillNotReady). */
    inline constexpr int32 MaxWaits = 300;

    /** Which texture has which tile. Plain bookkeeping on the game thread; it draws nothing. */
    class REALISTICSENSORS_API FTileBook
    {
    public:
        /** A capture starts: the tiles asked for from here on are needed together. */
        void BeginCapture() { ++Capture; }

        /**
         * The tile of a texture: the one it has, else a free one, else the one that was asked for longest ago. A tile this
         * capture asked for already is never taken.
         * @param Texture  The texture.
         * @return The tile, or INDEX_NONE when this capture has asked for NumTiles others.
         */
        int32 TileFor(const UTexture& Texture);

        /** A tile's own state. */
        struct FTile
        {
            TWeakObjectPtr<const UTexture> Texture;
            /** The capture that asked for it last. */
            uint64 AskedIn = 0;
            /** The capture that last queued it for drawing; 0: it does not hold its texture yet. */
            uint64 QueuedIn = 0;
            /** The capture that gave it the tile. */
            uint64 GivenIn = 0;
        };
        FTile Tiles[NumTiles];

        /** The capture that asks now. */
        uint64 Capture = 0;

        /** The pictures a wait has given up on (WaitFor): not waited for again until they have been ready. */
        TSet<TWeakObjectPtr<const UTexture>> GivenUp;

        /** The sensors that draw pictures (SetUsesPictures). */
        TSet<TWeakObjectPtr<const UObject>> Users;
    };

    /** A tile to draw. */
    struct FTileDraw
    {
        int32 Tile = 0;
        const FTextureResource* Source = nullptr;
        /** A picture that can change without a new texture: drawn at every capture. Else only when the texture is new. */
        bool bLive = false;
    };

    /** Why a picture has no tile. */
    enum class ENoTile : uint8
    {
        /** It is being built or streamed in: ask again at the next capture. */
        NotReady,
        /** The same, for MaxWaits captures and more. */
        StillNotReady,
        /** This capture has NumTiles others. */
        SheetFull,
        /** None was given, it is not a plain 2D texture, or it is the sheet itself. */
        NotAPicture,
    };

    /** The sheet's book, one for the process. @return It; game thread only. */
    REALISTICSENSORS_API FTileBook& Book();

    /**
     * The tile that holds a picture in this capture. A streamed texture is asked for in full first, and is not drawn before
     * it is all there. NOTE: a texture whose texels are written over in place (UTexture2D::UpdateTextureRegions) is not seen
     * to change: call UpdateResource on it, or give the spot a render target.
     * @param Texture  The picture; may be null.
     * @param Sheet    RT_ThermalPictures, which is no picture of its own.
     * @param Draws    Gets what has to be drawn into the sheet for it.
     * @param OutWhy   Why there is none; written only then.
     * @return The tile, or INDEX_NONE.
     */
    REALISTICSENSORS_API int32 TileToDraw(UTexture* Texture, const UTexture* Sheet, TArray<FTileDraw>& Draws, ENoTile& OutWhy);

    /** How long a recording's start waits for its pictures, s. NOTE: the game thread answers no RPC meanwhile, and the engine's
     *  web server drops a connection that is idle for 15 s: stay well below that. */
    inline constexpr double WaitAtStart_s = 10.0;

    /**
     * Wait until pictures are built, streamed in at full size and on the card, so that a recording's first frame has them
     * all. One that is not there in time is not waited for again until it has been ready. Where nothing can be rendered
     * (-nullrhi) nothing is waited for.
     * @param Textures    The pictures; what is no plain 2D texture is passed over.
     * @param Deadline_s  How long to wait at most. A read from the disk that has begun is waited for to its end all the same.
     * @return Those that are still not there, the ones not waited for among them; none where nothing can be rendered.
     */
    REALISTICSENSORS_API TArray<UTexture*> WaitFor(TConstArrayView<UTexture*> Textures, double Deadline_s = WaitAtStart_s);

    /**
     * Queue the draws: call it before the capture's render is queued.
     * @param Sheet  RT_ThermalPictures.
     * @param Draws  What TileToDraw gave.
     */
    REALISTICSENSORS_API void EnqueueDraws(UTextureRenderTarget2D& Sheet, TArray<FTileDraw>&& Draws);

    /**
     * Say whether a sensor draws pictures: at each of its captures, and that it does not when it stops. When the last one
     * stops, every tile is free again and no texture is held.
     * @param Sensor  The sensor.
     * @param bUses   Whether one of its spots has the shape of a picture.
     */
    REALISTICSENSORS_API void SetUsesPictures(const UObject& Sensor, bool bUses);
}
