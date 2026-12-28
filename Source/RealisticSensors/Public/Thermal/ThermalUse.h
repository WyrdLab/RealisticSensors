// ThermalUse.h — heat from use (RS ADR-0061): how warm the parts of a car in use are, as pure functions.
//
// A SPOT is a soft shape on an object (a bonnet, a tyre, an exhaust tip) with a rise above what the surface would
// otherwise read. Its rise follows the state of use in two first-order steps on the thermal clock:
//
//   warmth S:  goes to 1 while the engine runs and to 0 while it is off, with EngineWarm_s / EngineCool_s
//              (a spot that does not need the engine has S = 1)
//   rise   R:  goes to S * Curve(speed) * RiseScale with LagUp_s / LagDown_s
//
// A bonnet that gets warmer after the car stops needs no rule of its own: the engine is still hot and the curve of a
// standing car is the higher one. UThermalUseComponent holds the state and the clock, the thermal sensor packs the
// spots into HEAT LINES of its table (ThermalBranchTable.h), and ThermalSide.ush adds the largest rise at each pixel.
// Which spots a kind of object has, and where, is data: ThermalUseRecipes.h (RS ADR-0062).
//
// A line holds 24 spots. An object with more has several lines, each a GROUP of spots that lie close together; its first
// line also holds a ball around each group, and a pixel reads only the groups whose ball reaches it.
//
// A PRINT (ThermalPrint.h, RS ADR-0063) lies in the same lines: a shape that pulls the surface toward the temperature of what
// touched it. The prints of an object are groups of their own after its spots', put together such that any two that reach one
// another are drawn in the order of their age.
#pragma once

#include "CoreMinimal.h"
#include "Thermal/ThermalBranchTable.h"
#include "ThermalUse.generated.h"

class UTexture;

/** The shape of a warm spot, in its own space where it reaches from -1 to 1 on each axis. */
UENUM(BlueprintType)
enum class EThermalUseShape : uint8
{
    Ellipsoid,
    Box,
    /** Its axis is the spot's own Z. */
    Cylinder,
    /** The outline of a picture (Picture), laid onto the surface as PictureLay says. The spot's X is the picture's right and
     *  its Y the picture's down. */
    Picture,
};

/** How a spot's picture is laid onto the surface. */
UENUM(BlueprintType)
enum class EThermalPictureLay : uint8
{
    /** Thrown flat, as a slide projector does: the spot's Z points from the surface to where it is thrown from. */
    Flat,
    /** Wrapped round a pipe or an arm: the spot sits on the axis of the pipe, which is its Y, and its Z points to where the
     *  middle of the picture lies. Half its size: X = half the picture's width measured along the surface, Y = half its
     *  height, Z = the pipe's radius. */
    Wrapped,
    /** By the model's own texture layout (UV 0): the picture fills the rectangle LayoutFrom to LayoutTo of it. The spot's box
     *  only bounds where: nothing outside it is warm. */
    ByTexture,
};

/** Which way of the actor's own axes a vehicle's front points. */
UENUM(BlueprintType)
enum class EThermalUseFront : uint8
{
    PlusX  UMETA(DisplayName = "+X"),
    MinusX UMETA(DisplayName = "-X"),
    PlusY  UMETA(DisplayName = "+Y"),
    MinusY UMETA(DisplayName = "-Y"),
};

/** What a warm spot is like, wherever it lies. A time constant of 0 means at once. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FThermalUseLaw
{
    GENERATED_BODY()

    /** Its name in the records and in set_thermal_use's answer. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    FName Name;

    /** The shape the spot warms the surface inside of. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    EThermalUseShape Shape = EThermalUseShape::Ellipsoid;

    /** The picture of a Picture spot: its red channel, linear, 0 to 1, times the rise. A render target is read again at every
     *  capture. A 2D texture; not a virtual one. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (EditCondition = "Shape == EThermalUseShape::Picture"))
    TObjectPtr<UTexture> Picture;

    /** How the picture is laid on. Flat and wrapped it warms only what faces it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (EditCondition = "Shape == EThermalUseShape::Picture"))
    EThermalPictureLay PictureLay = EThermalPictureLay::Flat;

    /** The place in the model's texture layout (UV 0, each 0 to 1) of the picture's left and upper edge. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (EditCondition = "Shape == EThermalUseShape::Picture && PictureLay == EThermalPictureLay::ByTexture"))
    FVector2D LayoutFrom = FVector2D(0.0, 0.0);

    /** The place in the model's texture layout of the picture's right and lower edge; above LayoutFrom in both, or nothing
     *  is drawn. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (EditCondition = "Shape == EThermalUseShape::Picture && PictureLay == EThermalPictureLay::ByTexture"))
    FVector2D LayoutTo = FVector2D(1.0, 1.0);

    /** The outer share of the shape over which the rise falls smoothly to 0. 0: a hard edge. A picture has an edge of its
     *  own: flat it is the share of the spot's depth, wrapped that of how far a surface may lie from the pipe's radius, and by
     *  the texture layout it is not read. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float SoftEdge = 0.5f;

    /** A cylinder's bore: the inner share of its radius that the spot leaves alone (a tyre around its wheel). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (ClampMin = "0.0", ClampMax = "0.9"))
    float Hollow = 0.0f;

    /** The settled rise of a standing vehicle, °C. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    float RiseStanding_C = 10.0f;

    /** The settled rise at 40 km/h, °C; between the three speeds the rise is linear. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    float RiseTown_C = 10.0f;

    /** The settled rise at 110 km/h and above, °C. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    float RiseMotorway_C = 10.0f;

    /** Whether the engine's warmth feeds it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    bool bNeedsEngine = true;

    /** Time constant of the engine's warmth here while the engine runs, s. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (ClampMin = "0.0"))
    float EngineWarm_s = 600.0f;

    /** The same with the engine off, s. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (ClampMin = "0.0"))
    float EngineCool_s = 3600.0f;

    /** Time constant of the surface while it warms, s. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (ClampMin = "0.0"))
    float LagUp_s = 120.0f;

    /** Time constant of the surface while it cools, s. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (ClampMin = "0.0"))
    float LagDown_s = 120.0f;

    /** A type name of the sensor's material library: the spot then warms that type's slots alone. A name the library
     *  does not have: a Warning once, and the spot warms every slot. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    FName OnlyType;
};

/** One warm spot on an actor. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FThermalUseSpot : public FThermalUseLaw
{
    GENERATED_BODY()

    /** What it rides on: the name of one of the actor's components, or of a bone or socket of its meshes. Empty: the
     *  actor's root. While the actor has no part of that name the spot is not drawn, and a line of the log says so. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    FName RidesOn;

    /** Where it sits on that, cm and degrees. Scale is not read: neither this one nor the actor's. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    FTransform Local;

    /** Half its size along its own axes, cm. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    FVector HalfExtent_cm = FVector(20.0);
};

namespace RS::Thermal::Use
{
    /** The speeds the three rises of a spot stand for, km/h. */
    inline constexpr float TownSpeed_kmh = 40.0f;
    inline constexpr float MotorwaySpeed_kmh = 110.0f;
    /** The most spots a heat line holds. */
    inline constexpr int32 MaxSpotsPerLine = 24;
    /** The most heat lines an object has. */
    inline constexpr int32 MaxLinesPerObject = 10;
    /** The most spots one object carries. */
    inline constexpr int32 MaxSpots = MaxSpotsPerLine * MaxLinesPerObject;
    /** Texels of one spot in a heat line. */
    inline constexpr int32 SpotTexels = 4;
    /** The first texel of an object's groups, in its first line after the spots; two texels a group. */
    inline constexpr int32 GroupTexel = 1 + MaxSpotsPerLine * SpotTexels;
    /** The first of a line's texels for what a print has more than a spot, after the groups; two prints a texel. */
    inline constexpr int32 PrintTexel = GroupTexel + 2 * MaxLinesPerObject;
    static_assert(PrintTexel + MaxSpotsPerLine / 2 <= Branch::LineTexels, "the spots, the groups and the prints fit a line of the values picture");
    /** The outer part of a print's reach along its normal over which it fades out, as a share of that reach. */
    inline constexpr float PrintDepthEdge = 0.5f;
    /** A blurred print's picture is blurred alike both ways up to this many times as long as it is wide; a longer one is blurred
     *  too much along its length. The filter takes more texels the longer it is (RsThermalPictureSoft). */
    inline constexpr float PrintLongest = 4.0f;
    /** Added to a group's ball, cm: more than the rounding of a world position in floats. */
    inline constexpr float BallMargin_cm = 0.1f;
    /** What a picture's place in the shape number stands for: Picture + its lay (EThermalPictureLay) + this many times its
     *  tile of the picture sheet. */
    inline constexpr int32 ShapeNumbers = 8;
    /** A picture is as warm as it says where the surface turns to it with this cosine or more, and cold edge-on. */
    inline constexpr float PictureFacing = 0.3f;
    /** How far a surface may lie from the radius a wrapped picture is meant for, as a share of that radius. */
    inline constexpr float WrapReach = 0.5f;
    /** Steps of a texture layout from 0 to 1 that a picture's rectangle is written in, two numbers to a float. */
    inline constexpr float LayoutSteps = 4095.0f;

    /** Where a spot is in its two steps. */
    struct FState
    {
        /** The engine's warmth at the spot, 0 to 1. */
        double Warmth = 1.0;
        /** The surface's rise, °C. */
        double Rise_C = 0.0;
    };

    /** The state of use a step is taken in. */
    struct FDrive
    {
        bool bEngineOn = true;
        float Speed_kmh = 0.0f;
        float RiseScale = 1.0f;
    };

    /**
     * A spot's settled rise at a speed, its engine warm.
     * @param Spot       The spot.
     * @param Speed_kmh  The speed; below 0 counts as 0.
     * @return The rise, °C: linear between the three speeds, held beyond the last.
     */
    REALISTICSENSORS_API float CurveRise_C(const FThermalUseSpot& Spot, float Speed_kmh);

    /**
     * The state a spot settles to when nothing changes any more.
     * @param Spot   The spot.
     * @param Drive  The state of use.
     * @return The settled state.
     */
    REALISTICSENSORS_API FState Settled(const FThermalUseSpot& Spot, const FDrive& Drive);

    /**
     * Let a spot follow a state of use for a time. The pair of first-order steps is solved exactly, so one step of an
     * hour gives what many small ones give while the state of use stays the same.
     * @param Spot   The spot.
     * @param State  Its state before.
     * @param Drive  The state of use during the whole step.
     * @param Dt_s   The step, s of the thermal clock; not above 0 or not finite: nothing changes.
     * @return Its state after.
     */
    REALISTICSENSORS_API FState Step(const FThermalUseSpot& Spot, const FState& State, const FDrive& Drive, double Dt_s);

    /**
     * A spot of a car that was parked some time ago, after a town drive long enough to settle.
     * @param Spot         The spot.
     * @param RiseScale    The component's factor on every rise.
     * @param Minutes      How long ago it was parked and its engine switched off.
     * @return Its state now.
     */
    REALISTICSENSORS_API FState ParkedSince(const FThermalUseSpot& Spot, float RiseScale, double Minutes);

    /** What an `RS_ThermalUse=` tag asks for. */
    struct FUseTag
    {
        /** `off`: the object is not in use, whatever its label says (RS ADR-0064). Nothing else of the tag counts then. */
        bool bOff = false;
        /** The recipe, as the list of known ones spells it. */
        FName Recipe;
        bool bEngineOn = true;
        /** km/h; below 0: the speed the actor is seen to move at. */
        float Speed_kmh = -1.0f;
        /** Minutes since it was parked; below 0: not a parked car. */
        float Parked_min = -1.0f;
        float Rise = 1.0f;
        EThermalUseFront Front = EThermalUseFront::PlusX;
    };

    /**
     * Read the value of an `RS_ThermalUse=` tag:
     * `<recipe>[,engine=on|off][,speed=<km/h>][,parked=<minutes>][,rise=<factor>][,front=+x|-x|+y|-y]`, or `off` alone.
     * @param Value     The text after the `=`; upper and lower case are the same.
     * @param Recipes   The names of the recipes there are (UThermalWorldSubsystem::UseRecipeNames).
     * @param Out       What it asks for; written only on success.
     * @param OutError  What is wrong with it, in words.
     * @return False when any part is unknown, given twice, out of range or against another part: nothing of the tag
     *         is to be applied then.
     */
    REALISTICSENSORS_API bool ParseTag(const FString& Value, TConstArrayView<FName> Recipes, FUseTag& Out, FString& OutError);

    /** A spot, or a print, as one picture draws it. */
    struct FDrawnSpot
    {
        /** Its place and turn in the world, no scale. */
        FTransform World;
        FVector HalfExtent_cm = FVector(1.0);
        EThermalUseShape Shape = EThermalUseShape::Ellipsoid;
        float SoftEdge = 0.5f;
        float Hollow = 0.0f;
        float Rise_C = 0.0f;
        /** The one column of the index picture it warms, or -1 for all. */
        int32 OnlyColumn = INDEX_NONE;
        /** The picture of a Picture spot, and its tile of the picture sheet (ThermalPictures.h): none, the spot is left out. */
        UTexture* Picture = nullptr;
        int32 Tile = INDEX_NONE;
        /** Its place in its component's list (UThermalUseComponent::GetSpotRises). */
        int32 Place = INDEX_NONE;
        /** How a picture lies, and its rectangle of the texture layout (EThermalPictureLay). */
        EThermalPictureLay Lay = EThermalPictureLay::Flat;
        FVector2D LayoutFrom = FVector2D(0.0, 0.0);
        FVector2D LayoutTo = FVector2D(1.0, 1.0);

        /** A print: it pulls the surface toward Touch_C by its share, and Rise_C, Hollow and OnlyColumn are not read. Its SoftEdge
         *  is the width of the edge, for a Box in cm and for an Ellipsoid or a Cylinder as a share of the shape. All but an
         *  Ellipsoid warm only what faces their Z. */
        bool bPrint = false;
        float Touch_C = 0.0f;
        /** The share in its middle, 0 to 1; a Box has OldShare at its -X end and this one at its +X end. */
        float Share = 0.0f;
        float OldShare = 0.0f;
        /** How wide a picture is blurred, cm. */
        float Blur_cm = 0.0f;
    };

    /**
     * Whether a picture by the texture layout has a rectangle that holds nothing: it is not drawn.
     * @param Spot  The spot.
     * @return True where LayoutTo is not beyond LayoutFrom both ways; false for any other kind of spot.
     */
    REALISTICSENSORS_API bool HasEmptyLayout(const FDrawnSpot& Spot);

    /**
     * A spot's name as JSON has it (a frame's metadata, set_thermal_use). In lower case, always: a packaged game keeps no
     * letter case of a name, it gives whichever spelling the process met first.
     * @param Spot  The spot's name.
     * @return The name in lower case.
     */
    REALISTICSENSORS_API FString WrittenName(FName Spot);

    /**
     * How many heat lines an object takes.
     * @param NumSpots  The spots it carries.
     * @return One for every MaxSpotsPerLine, at least 1 and at most MaxLinesPerObject.
     */
    constexpr int32 LinesFor(int32 NumSpots) { return FMath::Clamp((NumSpots + MaxSpotsPerLine - 1) / MaxSpotsPerLine, 1, MaxLinesPerObject); }

    /**
     * The most prints an object carries beside its spots: spots and prints share its lines, and no line holds both.
     * @param NumSpots  The spots it carries.
     * @return 0 to MaxSpots.
     */
    constexpr int32 MaxPrintsBeside(int32 NumSpots) { return NumSpots > 0 ? MaxSpots - MaxSpotsPerLine * LinesFor(NumSpots) : MaxSpots; }

    /**
     * Pack an object's heat lines. Each line: texel 0 = (the number of its spots, the point all positions count from, cm);
     * then per spot four texels: three rows that turn a world position, counted from that point, into the spot's own space
     * (its half size is 1), then (rise °C, soft edge, shape + bore, or a picture's number (ShapeNumbers), the one column it
     * warms or -1). Two lays of a picture write other rows. Wrapped: x counts 1 + WrapReach radii and z half the picture's
     * width, so that the first row still tells most pixels that they are too far. By the texture layout: the third row is
     * (1 / half the box's z, the box's z of the point all positions count from, the rectangle's from and to, two numbers
     * each); the box's z direction follows from the other two rows. In the first line, from GroupTexel on, two texels a group: (its ball's centre, counted from
     * that point, and radius, cm; 0 ends the groups), then (its line's number, 1 for a group of prints, 0, 0).
     *
     * Up to MaxSpotsPerLine spots are one group, in their own order. More are split by place, at the middle of the longest
     * side, again and again. NOTE: that is for spots alone, whose order says nothing.
     *
     * A print's four texels are a spot's, its share in the place of the rise. From PrintTexel on it has two numbers more, two
     * prints a texel: the toucher's temperature °C, and its blur, cm, for a picture or its share at the -X end for a Box.
     * The later one pulls at what the earlier ones left, so where two reach one another the older one comes first: a print goes
     * into a group only once every older one that reaches it has its place, near ones together where that leaves a choice. The
     * prints' groups come after the spots'.
     * @param Spots    The spots, and the prints from the oldest on. Left out: those past what the lines hold, those with a value
     *                 that is not finite or a size not above 0, those with no rise (share) above 0, pictures without a tile,
     *                 and those with an empty rectangle of the texture layout.
     * @param Origin   The point to count from: near the object, so the numbers stay small.
     * @param Numbers  The numbers of the object's lines in the values picture, the first one first; at most
     *                 MaxLinesPerObject. They need not lie side by side.
     * @return The lines, one for each number, in their order.
     */
    REALISTICSENSORS_API TArray<Branch::FLine> PackHeatLines(TConstArrayView<FDrawnSpot> Spots, const FVector& Origin,
                                                             TConstArrayView<int32> Numbers);

    /** The surface at a pixel, as the shader knows it. */
    struct FSurfacePoint
    {
        /** World position, cm. */
        FVector3f WorldPos = FVector3f::ZeroVector;
        /** The mesh's normal, on the side that is seen. */
        FVector3f Normal = FVector3f::UpVector;
        /** How much of the surface the pixel covers across, cm: it says how far a picture is blurred. */
        float Pixel_cm = 0.0f;
        /** The column of the pixel's material. */
        int32 Column = 0;
        /** The place in the mesh's texture layout (UV 0), and how far it moves from this pixel to the one beside it and to the
         *  one below it. */
        FVector2f UV = FVector2f::ZeroVector;
        FVector2f UVBeside = FVector2f::ZeroVector;
        FVector2f UVBelow = FVector2f::ZeroVector;
        /** What the surface reads without any spot or print, °C. */
        float Own_C = 0.0f;
        /** Whether that is a given temperature (fixed, or a heat-pattern texture's): then no spot raises it; a print still
         *  pulls it. */
        bool bGiven = false;
    };

    /**
     * What the shader reads at a point (ThermalSide.ush, RsThermalHeatFromUse, line for line): the surface's own temperature,
     * raised by the largest rise of an object's spots there, never their sum; then pulled toward each print's toucher, the
     * oldest print first: T = T + share x (T_touch - T).
     * @param LineAt     Gives a line of the values picture by its number.
     * @param First      The number of the object's first heat line.
     * @param At         The point.
     * @param PictureAt  Gives a picture's value by its tile, the place in it (0 to 1 to the right and down) and the mip;
     *                   where a print's blur is wider than the pixel, the shader reads it with RsThermalPictureSoft, which
     *                   takes more texels of that mip along the picture's shorter side.
     * @return The temperature, °C; At.Own_C where nothing reaches.
     */
    REALISTICSENSORS_API float HeatAt_C(TFunctionRef<const Branch::FLine&(int32 Line)> LineAt, int32 First, const FSurfacePoint& At,
                                        TFunctionRef<float(int32 Tile, FVector2f UV, float Mip)> PictureAt);
}
