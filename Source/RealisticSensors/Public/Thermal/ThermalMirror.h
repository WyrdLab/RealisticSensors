// ThermalMirror.h — what stands around a smooth surface, for its mirror picture, as pure functions.
//
// A smooth surface mirrors the sky and the ground (RS ADR-0060). With FThermalConfig::bMirrorNeighbours it mirrors the walls,
// cars and people around it too. The sensor keeps a list of at most MaxBoxes boxes a capture, each with a turn of its own and,
// for each of its six sides, the radiance that side sends; the shader follows the mirrored direction to the nearest box it meets
// (Shaders/Private/ThermalSide.ush, RsThermalNeighbours).
//
// What happens here, in the order a capture does it:
//   Join         the many pieces of one piece of ground (a wall of 300) become few boxes. Run again only for ground whose pieces
//                came, went or moved, or grew apart in temperature.
//   IsFlat, IsOpenUnder   a road is the ground, which a mirror shows already; a canopy is not.
//   FChooser     of all boxes, those that show most from the camera, and how far each has faded in.
//   SideRadiance what one side sends, from the values its pixels are drawn with.
//   InsetsOn     the doors and windows of a joined wall that look unlike it: spots on its side.
//   WarmEnd      how far the scale the reflected radiance travels on may stretch for a hot thing, and where its steps turn coarse.
//   ReachOf      with rays in place of the list (FThermalConfig::bMirrorRays; RS ADR-0067), which can meet anything that is drawn:
//                the coldest and the hottest a value set's pixels can be, for the same scale.
//   ReadHandedOver   what a mirroring pixel hands over to the rays, read back; a copy of the shader's, for the tests.
//   PackBoxes    the list, as lines of the values picture; Neighbours is the shader's search over them, for the tests.
//
// One rule, one place: the sensor packs with these functions, the shader reads the same positions (a change here is a change
// there), and the automation tests call them on made-up things.
#pragma once

#include "CoreMinimal.h"
#include "Thermal/ThermalBranchTable.h"

namespace RS::Thermal::Mirror
{
    /** The most boxes a sensor's list holds. */
    inline constexpr int32 MaxBoxes = 64;
    /** The most spots of one box: the warm spots of an object in use, the doors and windows of a wall. A front of 20 m and five
     *  floors has some 30 windows. */
    inline constexpr int32 MaxSpots = 32;
    /** Of these, the most warm spots of an object in use. */
    inline constexpr int32 MaxWarmSpots = 8;
    /** The most spots of the whole list. */
    inline constexpr int32 MaxListSpots = 512;
    /** The boxes of one group, whose ball a ray must meet before any of them is looked at. */
    inline constexpr int32 GroupSize = 8;
    /** The sides of a box: -X, +X, -Y, +Y, -Z, +Z of its own axes. */
    inline constexpr int32 NumSides = 6;

    /** The texels of one box: three rows that turn a point into the box's own measure (-1 to 1 inside), then
     *  (its object's row, SpotBase times its first spot plus its number of spots, its rank, how solid it is along X), then the
     *  places of its six sides, then how solid it is along Y and Z. */
    inline constexpr int32 BoxTexels = 6;
    /** What a box's first spot is multiplied by, so that its number of spots fits into the same number. */
    inline constexpr int32 SpotBase = 64;
    /** The texels of one spot: (its middle, its place), (its half sizes, 0), in its box's measure. */
    inline constexpr int32 SpotTexels = 2;
    inline constexpr int32 BoxesPerLine = Branch::LineTexels / BoxTexels;
    inline constexpr int32 SpotsPerLine = Branch::LineTexels / SpotTexels;
    /** The first line of the list: (the number of groups, the point all positions count from), (the least and the greatest
     *  place in the list, 0, 0), then a group's (middle, radius) and (first box, number of boxes, 0, 0). */
    inline constexpr int32 GroupTexel = 2;
    /** The boxes' first line and the spots', counted from the list's first. */
    inline constexpr int32 FirstBoxLine = 1;
    inline constexpr int32 FirstSpotLine = FirstBoxLine + (MaxBoxes + BoxesPerLine - 1) / BoxesPerLine;
    static_assert(MaxSpots < SpotBase && FirstSpotLine + (MaxListSpots + SpotsPerLine - 1) / SpotsPerLine == Branch::MirrorLines,
                  "the list has the lines the table keeps for it");

    /** A box with a turn of its own, cm. */
    struct FBoxShape
    {
        FVector Centre = FVector::ZeroVector;
        FQuat Turn = FQuat::Identity;
        /** Half its size along each of its axes. */
        FVector Half = FVector(1.0);
    };

    /**
     * How far a turned box reaches along the axes of another frame.
     * @param Frame  The frame.
     * @param Turn   The box's turn.
     * @param Half   Its half sizes along its own axes.
     * @return Half its reach along each of the frame's axes.
     */
    REALISTICSENSORS_API FVector HalfIn(const FQuat& Frame, const FQuat& Turn, const FVector& Half);

    /** How warm a thing looks from the side, °C, in shade and in full sun: what two pieces are compared by. */
    struct FLooks
    {
        float Shade_C = 0.0f;
        float Sun_C = 0.0f;
    };

    /** One thing that may stand in a mirror and stands still: a drawn component, or one instance of an instanced one. */
    struct FPiece
    {
        FBoxShape Shape;
        /** Its own number, the same from capture to capture. */
        uint64 Id = 0;
        FLooks Looks;
        /** Seen along each axis of its box, how much of the box's outline it covers, 0 to 1: a railing is not a wall. */
        FVector3f Solid = FVector3f::OneVector;
        /** How much of the box the boxes of its mesh take up (Thermal/MeshBoxes.h), 0 to 1. */
        float Filled = 1.0f;
    };

    /** A box of one piece, or of several joined. */
    struct FJoined
    {
        FBoxShape Shape;
        /** The least of its pieces' numbers. */
        uint64 Id = 0;
        /** As FPiece::Solid, for all its pieces together. */
        FVector3f Solid = FVector3f::OneVector;
        /** The pieces, as places in Join's list. */
        TArray<int32> Pieces;
    };

    /** Two pieces are joined only while all of the joined box's pieces look alike within this, °C (in shade, and in sun). */
    inline constexpr float JoinSpread_C = 3.0f;
    /** A piece that ends up inside a joined box may differ by this much, °C, and vanishes in it: a window pane in a wall. One
     *  that differs more forbids the box: a hot thing in a cold wall is seen in the mirror, so it stays a box of its own. The
     *  same everywhere and always: a limit that rises with the number of boxes in the world changes a wall here when a house
     *  is built there. */
    inline constexpr float SwallowSpread_C = 10.0f;
    /** What a joined box holds must fill this share of it at least. */
    inline constexpr double JoinFill = 0.75;
    /** The same for a box no longer than SmallBox_cm: a thing of that size is seen as itself. A car's body and its cabin
     *  fill 0.78 of a common box, and the bonnet would lose its windscreen in it. */
    inline constexpr double JoinFillSmall = 0.9;
    inline constexpr double SmallBox_cm = 600.0;
    /** What vanishes in a joined box may stick out of it by JoinTouch_cm and this share of the box's half size: a cornice does, a
     *  car's body does not vanish in a box round its four wheels. */
    inline constexpr double JoinBeyond = 0.2;
    /** Two are joined only when they are solid alike within this: a tree is not part of the wall behind it. */
    inline constexpr float JoinSolid = 0.25f;
    /** For that count every box is at least this thick, cm: a cornice or a pillar on a wall is no reason to keep it apart. */
    inline constexpr double JoinThickness_cm = 50.0;
    /** Pieces that reach one another within this, cm, touch. */
    inline constexpr double JoinTouch_cm = 30.0;
    /** Two that do not touch are joined across a gap of up to this, cm, when other pieces fill at least half of the gap: the piers
     *  between the windows of a wall. A gap with nothing in it stays a gap: the alley between two houses. */
    inline constexpr double JoinAcross_cm = 300.0;
    /** Each side of a joined box lies where its pieces cover this share of it: a cornice that stands out of a wall does not carry
     *  the whole side out with it. The road at the foot of the wall would else stand in the box, not meet it (Neighbours), and show
     *  a line of cold sky there. */
    inline constexpr double JoinReached = 0.25;

    /** Of more pieces than this in one Join, those no longer than PileSize_cm are first heaped, PileSize_cm by PileSize_cm by
     *  PileSize_cm of ground to a heap where they look alike: 19,000 stones are a bed of stones, and none of them is worth a
     *  search of its own. */
    inline constexpr int32 PileFrom = 512;
    inline constexpr double PileSize_cm = 100.0;

    /**
     * Join pieces into boxes: from small to large, each box with the neighbour that it fills a common box with best, until no two
     * fit any more. The common box has the turn of the larger of the two.
     * @param Pieces  The things, in any order: they are taken by size and place, so the order changes nothing.
     * @return The boxes, by the first of their pieces in that order; every piece is in exactly one.
     */
    REALISTICSENSORS_API TArray<FJoined> Join(TConstArrayView<FPiece> Pieces);

    /** The order Join takes pieces in: by size, then place, then number. @param Pieces  The pieces. @return Their places in it. */
    REALISTICSENSORS_API TArray<int32> JoinOrder(TConstArrayView<FPiece> Pieces);

    /**
     * Whether a box is flat, as a road, a pavement, a painted line or a terrain tile is.
     * @param Shape  The box.
     * @return True up to 5 cm high; and up to 2 m high where it is no higher than 8 hundredths of its width (the square root of its
     *         area), so that a road that climbs counts and a low hall does not.
     */
    REALISTICSENSORS_API bool IsFlat(const FBoxShape& Shape);

    /** What lies this far below a flat box, cm, leaves it open: a car or a person fits between. */
    inline constexpr double OpenGap_cm = 100.0;

    /**
     * Whether there is something open under a flat box: a canopy, a bridge, an upper floor. It is no ground then, though the
     * camera sees it from above. A slab with nothing at all under it is ground.
     * @param Flat   The box.
     * @param Below  Given a point, the height of the first thing under it, cm; false when there is none.
     * @return True when under a third of it or more the first thing lies more than OpenGap_cm down.
     */
    REALISTICSENSORS_API bool IsOpenUnder(const FBoxShape& Flat, TFunctionRef<bool(const FVector& From, double& OutTop)> Below);

    /**
     * Where a plumb line meets a box.
     * @param Shape   The box.
     * @param From    The line's upper end.
     * @param OutTop  Out: the height where it enters the box, cm.
     * @return False when it misses the box, or the box reaches up to the point or above it.
     */
    REALISTICSENSORS_API bool TopUnder(const FBoxShape& Shape, const FVector& From, double& OutTop);

    /**
     * How much of the surroundings a box fills, seen from a point: the solid angle of a disc of its shadow's area at its nearest
     * point.
     * @param Shape  The box.
     * @param From   The point.
     * @return Steradians; a full half space, 2 pi, inside the box.
     */
    REALISTICSENSORS_API double Fills_sr(const FBoxShape& Shape, const FVector& From);

    /** A thing that was seen as the boxes of its mesh stays so until it fills this many times less than one box needs to be cut
     *  into them, or one at that size would change between the two and blink. */
    inline constexpr double Holding = 1.25;

    /** So many of the boxes that fill most are looked at more closely when there are too many. */
    inline constexpr int32 MaxCandidates = 256;
    /** A box is there in full once it shows this many times as much as the first one that found no place; as much as that one, not
     *  yet at all. So with the last of MaxCandidates, by what they fill, when there are more. */
    inline constexpr double FadeOver = 2.0;

    /** Chooses what the list holds: of the boxes it is offered at most MaxBoxes, those that fill most of the surroundings seen from
     *  the camera, each counted by how solid it is and, when there are too many, by how much of it shows past the others: a wall
     *  behind a wall wants no place. What shows is measured on the box's own sides, so it does not jump as the camera moves, and
     *  what a box has over the first one without a place fades it in. The choice comes from the boxes and the camera alone: not
     *  from the last list, nor from the order they are offered in. */
    class REALISTICSENSORS_API FChooser
    {
    public:
        explicit FChooser(const FVector& InCamera) : Camera(InCamera) {}

        /**
         * One box.
         * @param Shape  It.
         * @param Solid  How solid it is.
         * @param Id     Its number: settles which of two that fill the same goes first.
         * @param Tag    The caller's name for it.
         */
        void Offer(const FBoxShape& Shape, const FVector3f& Solid, uint64 Id, int64 Tag);

        /** @return What a box must fill to be taken as things stand, steradians: less is not worth an offer. */
        double Least_sr() const { return Best.Num() < MaxCandidates ? 0.0 : Best[0].Fills; }

        /** Count boxes that were not offered because they fill less than Least_sr. @param Num  How many. */
        void Skip(const int32 Num) { NumTooMany += Num; }

        /** A box that has a place. */
        struct FTaken
        {
            /** The caller's name for it. */
            int64 Tag = 0;
            /** How far it has faded in, 0 to 1 (FadeOver): it counts as solid as it is times this. 1 for all while none is left out. */
            float Share = 1.0f;
        };

        /** @return The boxes taken, the one that counts most first. */
        TArray<FTaken> Take();

        /** Left out because the camera stands in them: a room, a hollow mesh, a street in one mesh. */
        int32 NumAround = 0;
        /** Left out because the list is full. */
        int32 NumTooMany = 0;

    private:
        struct FOffer
        {
            double Fills = 0.0;
            uint64 Id = 0;
            int64 Tag = 0;
            int32 Shape = 0;       // its place in Shapes
            bool bHides = false;   // solid enough that what is behind it does not show
        };
        /** Counts each of Best by how much of it shows, and drops those that can come to nothing any more. @param Cut  What the largest that
         *  is not in Best may fill, 0 for none: what fills little more counts little, or it would take a place at once. */
        void MeasureWhatShows(double Cut);
        FVector Camera;
        TArray<FOffer> Best;   // a heap, the least first
        TArray<FBoxShape> Shapes;   // of every offer that had a place, for a time or for good
    };

    /** The sun, as the thermal side reads it from the scene line. */
    struct FSun
    {
        /** Toward it. */
        FVector Toward = FVector::UpVector;
        float Visibility = 0.0f;
    };

    /**
     * The temperature the pixels of one side are drawn with, from their value set: the base level, plus the sun pattern of a side
     * that faces this way. A fixed or textured surface gives its fixed value, or the middle of its texture's range.
     * NOTE: what differs from pixel to pixel (a texture's own colours, noise, heat sources) is left out.
     * @param Values  The value set's line.
     * @param Normal  Where the side faces.
     * @param Sun     The sun.
     * @param Lit     1 in the sun, 0 in shade.
     * @return °C.
     */
    REALISTICSENSORS_API float SideTemperature_C(const Branch::FLine& Values, const FVector& Normal, const FSun& Sun, float Lit);

    /** The radiances around a surface, in the sensor's radiance model's units. */
    struct FSurroundings
    {
        /** The picture's surroundings as ResolveShine gives them: places between their own ReflectedCold and ReflectedWarm. */
        const Branch::FShineValues& Shine;
        /** A black surface's radiance at a temperature, °C. */
        TFunctionRef<float(float T_C)> RadianceOf;
    };

    /**
     * What one side sends: emissivity times its own radiance, and the rest of what comes from sky and ground at its lean, as the
     * decode gives a matt pixel.
     * @param Values  The value set's line.
     * @param T_C     Its temperature.
     * @param Normal  Where the side faces.
     * @param Around  The surroundings.
     * @return The radiance.
     */
    REALISTICSENSORS_API float SideRadiance(const Branch::FLine& Values, float T_C, const FVector& Normal, const FSurroundings& Around);

    /** One spot of a listed box, on one of its sides. */
    struct FListedSpot
    {
        /** Its middle and half sizes in the box's own measure (-1 to 1 inside). */
        FVector Middle = FVector::ZeroVector;
        FVector Half = FVector(1.0);
        float Radiance = 0.0f;
    };

    /** One box of the list. */
    struct FListed
    {
        FBoxShape Shape;
        int32 Row = 0;
        /** How much of its outline is solid, seen along each of its axes, times how far it has faded in (FChooser::FTaken); what lies
         *  behind it takes the rest. */
        FVector3f Solid = FVector3f::OneVector;
        /** What each side sends, in the radiance model's units. */
        float Radiance[NumSides] = {};
        TArray<FListedSpot, TInlineAllocator<MaxSpots>> Spots;
    };

    /**
     * Where a side of a box faces.
     * @param Shape  The box.
     * @param Side   0 to 5: -X, +X, -Y, +Y, -Z, +Z.
     * @return The unit vector out of it.
     */
    REALISTICSENSORS_API FVector SideNormal(const FBoxShape& Shape, int32 Side);

    /**
     * How much of the sun reaches a point past the boxes of the list: the side it is the middle of lies in light or shade.
     * @param Boxes   The list.
     * @param Own     The box the point is on: not looked at.
     * @param From    The point.
     * @param Toward  Toward the sun.
     * @return 1 in the open, 0 behind a solid box, between them behind a tree.
     */
    REALISTICSENSORS_API float SunPast(TConstArrayView<FListed> Boxes, int32 Own, const FVector& From, const FVector& Toward);

    /** The steps a reflected radiance's place travels in, ends to ends (ThermalPixelEncode.ush, RsThermalEncodeMirrorPixel). */
    inline constexpr float PlaceSteps = 1024.0f;
    /** The most that rounding to those steps may move a pixel that is a perfect mirror and reads as warm as the air, °C. */
    inline constexpr float MostRounding_C = 0.05f;
    /** With something hot in the list the stored place bends: this share of the steps lies below the bend, as fine as they are
     *  without it (ThermalPixelEncode.ush states it again). */
    inline constexpr float FineShare = 0.625f;
    /** The most that rounding may move such a pixel above the bend, °C, again by what a degree is worth at the air's temperature. */
    inline constexpr float MostRoundingHot_C = 0.5f;

    /** The warm end of the scale of the reflected radiance. */
    struct FWarmEnd
    {
        /** Its radiance: place 1. */
        float Warm = 0.0f;
        /** The place on the scale, linear in radiance, where the stored place bends (ThermalPixelDecode.h); 1: nowhere. */
        float Knee = 1.0f;
    };

    /**
     * How far up the scale of the reflected radiance goes. A hot thing in the list would stretch the scale until the cold sky, at
     * its other end, came in steps one can see. So up to where a step's rounding reaches MostRounding_C the scale stretches evenly;
     * for anything hotter it bends: FineShare of the steps stay as fine as that, and the rest reach up to the hot thing, or to where
     * their rounding reaches MostRoundingHot_C. What is hotter still is mirrored as hot as that.
     * @param Cold     The cold end.
     * @param Warm     The warm end without any neighbour: never lowered.
     * @param Hottest  The hottest radiance in the list.
     * @param PerC     How much a black surface's radiance grows with one °C where the pixels read: at the air's temperature, or
     *                 the ground's when that is colder.
     * @return The warm end, and the bend: none while nothing in the list is hotter than Warm and than the even scale reaches.
     */
    REALISTICSENSORS_API FWarmEnd WarmEnd(float Cold, float Warm, float Hottest, float PerC);

    /**
     * Move the surroundings onto a wider scale: the same radiances, as places between the new ends.
     * @param Shine  The surroundings; its ReflectedCold and ReflectedWarm become the new ends.
     * @param Cold   The new cold end, not above the old one.
     * @param Warm   The new warm end, not below the old one.
     */
    REALISTICSENSORS_API void Rescale(Branch::FShineValues& Shine, float Cold, float Warm);

    /** The coldest and the hottest that something can be, °C. */
    struct FReach
    {
        float Coldest_C = 0.0f;
        float Hottest_C = 0.0f;
    };

    /**
     * How cold and how hot a pixel of a value set can be, whatever part of the surface it shows: facing the sun or away from it, lit
     * or shaded, wet or dry, any colour of its temperature picture, next to a heat source or far from it.
     * NOTE: heat sources warm it to the hottest of them at most, or cool it to the coldest. The pixel's sum of several sources, each
     * at its nearest, could be more; it is then mirrored as hot as this.
     * @param Values         The value set's line, packed whole.
     * @param SunVisibility  FSun::Visibility.
     * @return The two temperatures, without the heat of use (Use::FDrawnSpot).
     */
    REALISTICSENSORS_API FReach ReachOf(const Branch::FLine& Values, float SunVisibility);

    /** The emissivity of a value set's pixels where the rain reaches them: a film of water sends more than most dry surfaces.
     *  @param Values  The value set's line, packed whole. @return It; the dry one's where the line has no wet surface. */
    REALISTICSENSORS_API float WetEmissivityOf(const Branch::FLine& Values);

    /** What a mirroring pixel hands over to the rays (ThermalSide.ush, RsThermalHandedOver). */
    struct FHandedOver
    {
        /** The roughness in force, with the rain; -1: the pixel mirrors nothing. */
        float Roughness = -1.0f;
        /** The share of what falls on it that it reflects at this angle. */
        float Reflected = 0.0f;
        /** How much of that it mirrors; the rest it scatters. */
        float Mirrored = 0.0f;
        float T_C = 0.0f;
    };

    /**
     * Read a pixel that was handed over: the emissivity in force in R, |T| in G, and in B the roughness in force where a finished
     * pixel has the place of what it mirrors (ThermalPixelDecode.h). A copy of the shader's, for the tests.
     * @param Pixel      The pixel.
     * @param Strength   The shine strength.
     * @param CosToView  The cosine between the mesh's normal and the way to the camera.
     * @return What it says.
     */
    REALISTICSENSORS_API FHandedOver ReadHandedOver(const FVector3f& Pixel, float Strength, float CosToView);

    /** A box is lengthened by this much, cm, into one that goes on where it ends. */
    inline constexpr double SeamLap_cm = 100.0;

    /**
     * Close the seams of the list: a wall cut where one piece of ground ends is two boxes end to end, and a rough surface, which
     * softens every box's edge, would show a line of sky between them. So a box is lengthened into the one it ends at, where that
     * one takes the added piece in whole: nothing stands anywhere that nothing stood before.
     * @param Boxes  The list; its shapes are lengthened.
     * @param Alike  Whether two of them, by their places in the list, look so alike that it does not matter which of them is seen.
     * @return Each box that was lengthened, with the box it reaches into now.
     */
    REALISTICSENSORS_API TArray<TPair<int32, int32>> CloseSeams(TArrayView<FListed> Boxes, TFunctionRef<bool(int32 A, int32 B)> Alike);

    /** A piece of a joined box is a spot of its own when it differs by InsetSpread_C or more from the wall, the middle temperature of
     *  the box's surface, as both look from the side. It comes in over the InsetFade_C before that, so that nothing blinks as the day warms. */
    inline constexpr float InsetSpread_C = 3.0f;
    inline constexpr float InsetFade_C = 1.0f;
    /** And when it is at least this long, cm, and as large as a square of that. */
    inline constexpr double InsetSize_cm = 50.0;

    /** A piece of a joined box as it shows on one of the box's sides: a door, a window. */
    struct FInset
    {
        /** Its place in the list it was found in. */
        int32 Piece = 0;
        /** Its middle on that side and its half sizes, cm, from the box's middle and along the box's axes: a plate in the side's plane. */
        FVector Middle = FVector::ZeroVector;
        FVector Half = FVector(1.0);
        /** Half its length times half its height, cm2: the measure they are ordered by. */
        double Area = 0.0;
    };

    /**
     * The pieces of a joined box that show on one of its sides and are of a size to be seen (InsetSize_cm): no deeper in it than
     * SpotReach_cm, and with no other piece before their middle. (A hole, an open door, is no piece, and shows as wall.)
     * @param Box     The joined box.
     * @param Side    0 to 5, as SideNormal has them.
     * @param Pieces  The boxes of everything it holds.
     * @param Wanted  Whether a piece, by its place in Pieces, is asked for.
     * @return The largest first, of equals the lowest: a wet road shows a front's foot first.
     */
    REALISTICSENSORS_API TArray<FInset> InsetsOn(const FBoxShape& Box, int32 Side, TConstArrayView<FBoxShape> Pieces, TFunctionRef<bool(int32 Piece)> Wanted);

    /** The order a list is packed in, so that where a pixel stands in two boxes, or two sides lie in one plane, the smaller box is
     *  met: by size, then place, whatever order they were chosen in.
     *  @param Boxes  The list; sorted. */
    REALISTICSENSORS_API void SortBySize(TArray<FListed>& Boxes);

    /**
     * Write the list into lines of the values picture.
     * @param Boxes   At most MaxBoxes, as SortBySize left them: a box's place is its rank.
     * @param Origin  The point all positions count from (the camera).
     * @param Cold    The radiance of place 0.
     * @param Warm    The radiance of place 1; a hotter one is written as 1.
     * @return As many lines as the list needs, the first one always; line i belongs at Branch::FirstMirrorLine + i.
     */
    REALISTICSENSORS_API TArray<Branch::FLine> PackBoxes(TConstArrayView<FListed> Boxes, const FVector& Origin, float Cold, float Warm);

    /** A rough surface mirrors into a lobe: how far it reaches up and down from the mirrored direction, per cm of the way, times the
     *  roughness squared. Down it ends at the surface itself, and to the sides it reaches less by the sine of the angle the ray
     *  leaves at: a low sun's streak on wet asphalt is long and narrow, and so is a wall's.
     *  NOTE: 3 is a fit: it gave the least error against 256 rays over the lobe of a GGX surface (alpha = roughness squared), on a
     *  wet street of boxes at roughness 0.1, 0.3 and 0.5. An even lobe stands in for that one, whose tails are longer. */
    inline constexpr float LobeReach = 3.0f;
    /** How far behind the side of its box a warm spot is still seen, cm: a bonnet lies lower than the roof its box ends at. */
    inline constexpr float SpotReach_cm = 30.0f;
    /** A pixel this near outside a box stands in it: it is on that box's own surface. */
    inline constexpr float StandingMargin_cm = 1.0f;
    /** Every step of a box's rank puts it this much farther away, cm: enough to settle a tie, too little to see. */
    inline constexpr float RankStep_cm = 0.001f;
    /** The boxes on a ray that are looked at: those that take the largest shares of it, up to the first that takes it whole. */
    inline constexpr int32 MaxMet = 4;
    /** From this share on a box takes a ray whole: what lies behind it is not looked at. */
    inline constexpr float WholeShare = 0.99f;

    /**
     * The shader's search (ThermalSide.ush, RsThermalNeighbours, line for line): what a mirrored ray meets.
     *   A pixel does not meet the box it stands in when that box may be its own: it carries the pixel's row, or none (joined
     *   things). It does meet the other boxes of its own object: that gives a bonnet its windscreen. A box of another row is met
     *   at once by a pixel that stands in it: the road under a car whose box dips into it.
     *   Each box takes its share, by how solid it is and how much of the lobe falls into its outline (LobeReach), and leaves the
     *   rest to what lies behind.
     * @param Lines      The list, as PackBoxes wrote it.
     * @param At         The pixel's place.
     * @param Toward     The mirrored direction, a unit vector.
     * @param Normal     Where the surface faces, a unit vector.
     * @param Row        The pixel's row, 0 without.
     * @param Roughness  The surface's roughness, 0 to 1.
     * @param Beyond     The place of the sky or ground that way: what is seen where no box is.
     * @return The place of what is mirrored.
     */
    REALISTICSENSORS_API float Neighbours(TConstArrayView<Branch::FLine> Lines, const FVector& At, const FVector& Toward, const FVector& Normal,
                                          int32 Row, float Roughness, float Beyond);
}
