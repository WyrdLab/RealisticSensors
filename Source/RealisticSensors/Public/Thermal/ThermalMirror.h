// ThermalMirror.h — what stands around a smooth surface, for its mirror picture, as pure functions.
//
// A smooth surface mirrors the sky and the ground (RS ADR-0060). With FThermalConfig::bMirrorNeighbours it mirrors the walls,
// cars and people around it too. The sensor keeps a list of at most MaxBoxes boxes a capture, each with a turn of its own and,
// for each of its six sides, the radiance that side sends; the shader follows the mirrored direction to the nearest box it meets
// (Shaders/Private/ThermalSide.ush, RsThermalNeighbours).
//
// What happens here, in the order a capture does it:
//   Join         many pieces (a wall of 300) become few boxes. Run again only when the things or their temperatures change.
//   Choose       of all boxes, those that fill most of the surroundings as seen from the camera.
//   SideRadiance what one side sends, from the values its pixels are drawn with.
//   WarmEnd      how far the scale the reflected radiance travels on may stretch for a hot thing.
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
    /** The most warm spots of one object in use that its mirror picture shows. */
    inline constexpr int32 MaxSpots = 8;
    /** The boxes of one group, whose ball a ray must meet before any of them is looked at. */
    inline constexpr int32 GroupSize = 8;
    /** The sides of a box: -X, +X, -Y, +Y, -Z, +Z of its own axes. */
    inline constexpr int32 NumSides = 6;

    /** The texels of one box: three rows that turn a point into the box's own measure (-1 to 1 inside), then
     *  (its object's row, its first spot, its number of spots, 0), then the places of its six sides. */
    inline constexpr int32 BoxTexels = 6;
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
    static_assert(FirstSpotLine + (MaxBoxes * MaxSpots + SpotsPerLine - 1) / SpotsPerLine == Branch::MirrorLines,
                  "the list has the lines the table keeps for it");

    /** A box with a turn of its own, cm. */
    struct FBoxShape
    {
        FVector Centre = FVector::ZeroVector;
        FQuat Turn = FQuat::Identity;
        /** Half its size along each of its axes. */
        FVector Half = FVector(1.0);
    };

    /** How warm a thing looks from the side, °C, in shade and in full sun: what two pieces are compared by. */
    struct FLooks
    {
        float Shade_C = 0.0f;
        float Sun_C = 0.0f;
    };

    /** One thing that may stand in a mirror: a drawn component, or one instance of an instanced one. */
    struct FPiece
    {
        FBoxShape Shape;
        /** Its own number, the same from capture to capture. */
        uint64 Id = 0;
        /** The row its pixels carry; 0: none, or one that does not tell it from its own neighbours. */
        int32 Row = 0;
        FLooks Looks;
        /** It is never joined to another: it moves, or it carries warm spots of its own. */
        bool bAlone = false;
    };

    /** A box of one piece, or of several joined. */
    struct FJoined
    {
        FBoxShape Shape;
        /** The least of its pieces' numbers. */
        uint64 Id = 0;
        /** Its piece's row; 0 when it was joined, for its pixels then carry many. */
        int32 Row = 0;
        /** The pieces, as places in Join's list. */
        TArray<int32> Pieces;
    };

    /** Two pieces are joined only while all of the joined box's pieces look alike within this, °C (in shade, and in sun). */
    inline constexpr float JoinSpread_C = 3.0f;
    /** A piece that ends up inside a joined box may differ by this much, °C, and vanishes in it: a window pane in a wall. One
     *  that differs more forbids the box: a hot thing in a cold wall is seen in the mirror, so it stays a box of its own. */
    inline constexpr float SwallowSpread_C = 10.0f;
    /** The same where the boxes that are left are more than the list holds. */
    inline constexpr float LooseSwallow_C = 20.0f;
    /** What a joined box holds must fill this share of it at least. */
    inline constexpr double JoinFill = 0.75;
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

    /**
     * Join pieces into boxes: from small to large, each box with the neighbour that it fills a common box with best, until no two
     * fit any more. The common box has the turn of the larger of the two.
     * @param Pieces  The things, in any order; the result does not depend on it as long as their numbers (Id) differ.
     * @return The boxes; every piece is in exactly one.
     */
    REALISTICSENSORS_API TArray<FJoined> Join(TConstArrayView<FPiece> Pieces);

    /**
     * Whether a box is flat, as a road, a pavement, a painted line or a terrain tile is.
     * @param Shape  The box.
     * @return True up to 5 cm high; and up to 2 m high where it is no higher than 8 hundredths of its width (the square root of its
     *         area), so that a road that climbs counts and a low hall does not.
     */
    REALISTICSENSORS_API bool IsFlat(const FBoxShape& Shape);

    /**
     * How much of the surroundings a box fills, seen from a point: the solid angle of a disc of its shadow's area at its nearest
     * point.
     * @param Shape  The box.
     * @param From   The point.
     * @return Steradians; a full half space, 2 pi, inside the box.
     */
    REALISTICSENSORS_API double Fills_sr(const FBoxShape& Shape, const FVector& From);

    /** What Choose took, and what it did not. */
    struct FChoice
    {
        /** The boxes in the list, as places in the given boxes. */
        TArray<int32> Taken;
        /** Left out because the camera stands in them: a room, a hollow mesh, a street in one mesh. */
        int32 NumAround = 0;
        /** Left out because the list is full. */
        int32 NumTooMany = 0;
    };

    /**
     * Choose what the list holds: at most MaxBoxes, those that fill most of the surroundings seen from the camera. Flat ones below
     * the camera are the ground, which a mirror shows already: they are left out and not counted.
     * @param Boxes   All boxes.
     * @param Camera  Where the camera is.
     * @param Held    The numbers of the last list's boxes: one of them gives its place only to one that fills a quarter more, or
     *                two of nearly one size would take turns and blink.
     * @return The choice, the largest first.
     */
    REALISTICSENSORS_API FChoice Choose(TConstArrayView<FJoined> Boxes, const FVector& Camera, const TSet<uint64>& Held);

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

    /** One warm spot of a listed box. */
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
     * Whether the way from a point to the sun meets a box of the list: the side it is the middle of lies in shade.
     * @param Boxes   The list.
     * @param Own     The box the point is on: not looked at.
     * @param From    The point.
     * @param Toward  Toward the sun.
     * @return True when one stands in the way.
     */
    REALISTICSENSORS_API bool IsInShade(TConstArrayView<FListed> Boxes, int32 Own, const FVector& From, const FVector& Toward);

    /** The steps a reflected radiance's place travels in, ends to ends (ThermalPixelEncode.ush, RsThermalEncodeMirrorPixel). */
    inline constexpr float PlaceSteps = 1024.0f;
    /** The most that rounding to those steps may move a pixel that is a perfect mirror and reads as warm as the air, °C. */
    inline constexpr float MostRounding_C = 0.05f;

    /**
     * How far up the scale of the reflected radiance goes. A hot thing in the list would stretch the scale until the cold sky, at
     * its other end, came in steps one can see; so the scale stops where a step's rounding reaches MostRounding_C, and what is
     * hotter is mirrored as hot as that.
     * @param Cold     The cold end.
     * @param Warm     The warm end without any neighbour: never lowered.
     * @param Hottest  The hottest radiance in the list.
     * @param PerC     How much a black surface's radiance grows with one °C where the pixels read: at the air's temperature, or
     *                 the ground's when that is colder.
     * @return The warm end.
     */
    REALISTICSENSORS_API float WarmEnd(float Cold, float Warm, float Hottest, float PerC);

    /**
     * Move the surroundings onto a wider scale: the same radiances, as places between the new ends.
     * @param Shine  The surroundings; its ReflectedCold and ReflectedWarm become the new ends.
     * @param Cold   The new cold end, not above the old one.
     * @param Warm   The new warm end, not below the old one.
     */
    REALISTICSENSORS_API void Rescale(Branch::FShineValues& Shine, float Cold, float Warm);

    /**
     * Write the list into lines of the values picture.
     * @param Boxes   At most MaxBoxes.
     * @param Origin  The point all positions count from (the camera).
     * @param Cold    The radiance of place 0.
     * @param Warm    The radiance of place 1; a hotter one is written as 1.
     * @return As many lines as the list needs, the first one always; line i belongs at Branch::FirstMirrorLine + i.
     */
    REALISTICSENSORS_API TArray<Branch::FLine> PackBoxes(TConstArrayView<FListed> Boxes, const FVector& Origin, float Cold, float Warm);

    /** How much further a mirrored ray spreads per cm it travels, times the roughness squared: the horizon's own softness (60
     *  degrees at roughness 1; ThermalSide.ush, HorizonRoughWidthDeg). */
    inline constexpr float SpreadPerCm = 1.04719755f;
    /** How far behind the side of its box a warm spot is still seen, cm: a bonnet lies lower than the roof its box ends at. */
    inline constexpr float SpotReach_cm = 30.0f;
    /** A pixel this near outside a box without a row stands in it: the pixel is on that box's own surface. */
    inline constexpr float StandingMargin_cm = 1.0f;

    /**
     * The shader's search (ThermalSide.ush, RsThermalNeighbours, line for line): what a mirrored ray meets.
     *   A box of the pixel's own row is never met. A box without a row is not met by a pixel that stands in it: it may be the
     *   pixel's own. A box of another row is met at once by a pixel that stands in it: the road under a car whose box dips into it.
     *   A rougher surface softens the edges: of the two nearest boxes each counts by how far inside its edge the ray passes.
     * @param Lines      The list, as PackBoxes wrote it.
     * @param At         The pixel's place.
     * @param Toward     The mirrored direction, a unit vector.
     * @param Row        The pixel's row, 0 without.
     * @param Roughness  The surface's roughness, 0 to 1.
     * @param Beyond     The place of the sky or ground that way: what is seen where no box is.
     * @return The place of what is mirrored.
     */
    REALISTICSENSORS_API float Neighbours(TConstArrayView<Branch::FLine> Lines, const FVector& At, const FVector& Toward, int32 Row,
                                          float Roughness, float Beyond);
}
