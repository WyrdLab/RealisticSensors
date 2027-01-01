// ThermalBranchTable.h — the table that material mode's thermal side reads, as pure functions.
//
// Material mode swaps no material: the scene's own materials carry a switch (MF_SensorSwitch) and a thermal side
// (MF_ThermalSide, Shaders/Private/ThermalSide.ush), which the thermal capture turns on with a bit of its own view's
// post-process user flags. The thermal side reads every per-surface value from one render target asset of the plugin
// (ValuesPath, RGBA32F, TableColumns x TableRows), written by the sensor. It holds, from left to right:
//
//   the VALUES picture (LineTexels x TableRows): line 0 is the SCENE line (sun, cast-shadow map, the id
//                      pass's switch); every other line is one value set, the scalars one pass instance of material
//                      mode holds, at the positions SurfaceScalarNames gives, then the value set's heat sources
//                      (texels ScalarTexels and up: what material mode puts into the set's own heat-source texture).
//                      The last MaxHeatLines lines are heat lines (RS ADR-0061): the warm spots of the objects in use, one
//                      to ten lines each (RS::Thermal::Use::PackHeatLines). No value set ever takes one.
//   the INDEX picture  (IndexColumns x TableRows, from texel FirstIndexTexel, its number in the red channel): cell
//                      (column, row) = the number of a line of the values
//                      picture, 0 = no line (the pixel draws as background). The ROW is one number on each object
//                      (custom primitive data, URsThermalBranchSettings::RowSlot); row 0 = no number, the line of the
//                      material's kind. The COLUMN is a scalar parameter of the material (ColumnParameterName): 0 for
//                      a material of no library type, 1 + i for library type i. The last column, HeatColumn, is no
//                      material's: there an object in use names its first heat line.
//   the PAST suns' shadow maps and the map of what the rain does not reach (from texel TableColumns on), there only while a
//                      sensor has shadow memory on or draws a wet surface: the sheet is made wider then
//                      (URsThermalShadowHistory, RS ADR-0059, RS ADR-0066).
//
// NOTE: one sheet, not one for each. Every texture the thermal side binds is one that every prepared material binds, and a
// shader takes 64: a large project's own materials come close to that by themselves, and one past it does not compile.
//
// The ROW an object carries belongs to its world, not to one sensor (TWorldRows): every material-mode sensor of a world
// draws through the same numbers, and each writes its own index and values pictures before its own capture, its own
// value sets in its own lines (FSensorCells: which line each of an object's columns reads, for that sensor).
//
// One rule, one place: the sensor packs with these functions, the shader reads the same positions (ThermalSide.ush
// names them again; a change here is a change there), and the automation tests call them on synthetic values.
#pragma once

#include "CoreMinimal.h"
#include "Thermal/ThermalSky.h"   // TiltTableEntries, SkyDirectionEntries

namespace RS::Thermal::Branch
{
    /** Texels of a line's scalars (the scalars, the written mark, the absorption detail). */
    inline constexpr int32 ScalarTexels = 8;
    /** Heat sources a line holds: material mode's UThermalWorldSubsystem::MaxHeatSourceSlots (the sensor asserts it). */
    inline constexpr int32 HeatSourceSlots = 64;
    /** Texels (RGBA, 4 floats each) of one line of the values picture: the scalars, then source i's (position cm, T K)
     *  at texel ScalarTexels + i and its (visibility, 0, 0, 0) at texel ScalarTexels + HeatSourceSlots + i, the layout of
     *  material mode's heat-source texture (ThermalHeatSources.ush) laid out along the line. */
    inline constexpr int32 LineTexels = ScalarTexels + 2 * HeatSourceSlots;
    /** Floats of one line. */
    inline constexpr int32 LineFloats = LineTexels * 4;
    /** The sheet's asset (made by Content/Python/thermal_scene_build.py). */
    inline constexpr const TCHAR* ValuesPath = TEXT("/RealisticSensors/Rendering/RT_ThermalBranchValues.RT_ThermalBranchValues");
    /** Columns of the index picture: column 0 = no library type, 1 + i = library type i, the last one HeatColumn. */
    inline constexpr int32 IndexColumns = 64;
    /** The column where an object in use names its first heat line (RS ADR-0061); 0 there: it has none. No material's column. */
    inline constexpr int32 HeatColumn = IndexColumns - 1;
    /** The sheet's column where the index picture starts: behind the values. */
    inline constexpr int32 FirstIndexTexel = LineTexels;
    /** Columns of the sheet without the past suns' maps. */
    inline constexpr int32 TableColumns = FirstIndexTexel + IndexColumns;
    /** The most types of a material library the table has a column for. */
    inline constexpr int32 MaxLibraryTypes = HeatColumn - 1;
    /** Rows of both pictures: object rows of the index, lines of the values. */
    inline constexpr int32 TableRows = 4096;
    /** The heat lines of one sensor, from the values picture's last line down: an object in use takes one for every 24 spots. */
    inline constexpr int32 MaxHeatLines = 256;
    /** The first heat line. */
    inline constexpr int32 FirstHeatLine = TableRows - MaxHeatLines;
    /** The lines of what stands around a mirroring surface (Thermal/ThermalMirror.h), just before the heat lines. They are kept
     *  whether a sensor lists neighbours or not, so its value sets have the same lines either way. */
    inline constexpr int32 MirrorLines = 12;
    /** The first of them: value sets are lines 1 up to this one. */
    inline constexpr int32 FirstMirrorLine = FirstHeatLine - MirrorLines;
    /** What the scene line names instead of FirstMirrorLine where rays find what stands around (RS ADR-0067): a mirroring pixel then
     *  hands over its roughness. */
    inline constexpr int32 RaysLine = -1;
    /** The scene line's number in the values picture; value sets are lines 1 and up. */
    inline constexpr int32 SceneLine = 0;

    /**
     * A heat line's number in the values picture.
     * @param Place  Its place among the heat lines, [0, MaxHeatLines).
     * @return The line: place 0 is the picture's last one.
     */
    constexpr int32 HeatLine(int32 Place) { return TableRows - 1 - Place; }

    /** The material's scalar parameter that names its column (written by the scene tool).
     *  @return "ThermalColumn". */
    REALISTICSENSORS_API FName ColumnParameterName();

    /** The material's scalar parameter that holds the mean linear luminance of its own BaseColor, measured by the scene
     *  tool: the colour that absorbs what the surface's table absorptivity says (RS ADR-0058). Below 0 = not measured.
     *  @return "ThermalColourMean". */
    REALISTICSENSORS_API FName ColourMeanParameterName();

    /**
     * The per-surface scalars a line holds, in line order: scalar k sits in texel k / 4, channel k % 4.
     * They are M_ThermalPass's scalar parameters, read from the pass instance a line stands for.
     * @return The names, 22 of them (texels 0 to 5; LineWetColourFloat comes after them).
     */
    REALISTICSENSORS_API const TArray<FName>& SurfaceScalarNames();

    /** Float index, in a line, of the "this line is written" mark (1). A line that reads 0 there was never written. */
    inline constexpr int32 LineWrittenFloat = 24;

    /** The texel of a line that holds the absorption detail: (AbsorptionSlope_C, strength, limit); its fourth channel is
     *  LineWetFloat's. */
    inline constexpr int32 AbsorptionDetailTexel = 7;
    /** Float of a value line: 1 + the wet share while rain has wetted its surface or it is not yet the dry one again (RS ADR-0066),
     *  0 for every other. NOTE: 1 more than the share, for a surface that has dried is still cooler for hours. */
    inline constexpr int32 LineWetFloat = AbsorptionDetailTexel * 4 + 3;
    /** Float of a value line, behind the scalars in texel 5: FWetSurface::ColourGainFactor. 0 where LineWetFloat is. */
    inline constexpr int32 LineWetColourFloat = 22;

    /** The most kept times of the sun and its shadow the thermal side sums: now, and the past ones (RS ADR-0059). */
    inline constexpr int32 MaxSuns = 12;
    /** Floats of a value line that say it has a memory (1); what its remembered pattern subtracts per unit of absorptivity
     *  (the sum of gain times pattern mean, °C); and the gain of the time before the oldest kept one. */
    inline constexpr int32 LineMemoryFloat = LineWrittenFloat + 1, LineMemoryMeanFloat = LineWrittenFloat + 2,
                           LineMemoryTailFloat = LineWrittenFloat + 3;
    /** The first texel of a value line that holds its kept times' gains: gain k at texel SunGainTexel + k / 3, channel
     *  1 + k % 3. These channels lie beside the heat sources' visibilities, which use the first one alone. */
    inline constexpr int32 SunGainTexel = ScalarTexels + HeatSourceSlots;
    /** The texel of a value line that holds the rest of its wet surface, in the channels 1 to 3, beside a visibility as the gains
     *  are: (FWetSurface::LessDry_C, GainFactor, AbsorptionSlope_C). */
    inline constexpr int32 WetTexel = SunGainTexel + (MaxSuns + 2) / 3;
    /** The scene line's past suns: texel PastSunTexel = (how many, the point their matrices count from, cm); then
     *  four texels each (PackPastSuns). */
    inline constexpr int32 PastSunTexel = 11;

    /** The scene line's surroundings, for a surface that mirrors (RS ADR-0060): texel ShineTexel = (the ground, the first line of
     *  the neighbours' list, 0 or RaysLine, the least change of a place worth its search, where the stored place bends); then the sky by
     *  tilt and by direction (FShineValues), four entries to a texel. */
    inline constexpr int32 ShineTexel = PastSunTexel + 1 + 4 * (MaxSuns - 1);
    inline constexpr int32 ShineTiltTexel = ShineTexel + 1;
    inline constexpr int32 ShineDirectionTexel = ShineTiltTexel + (TiltTableEntries + 3) / 4;
    /** The scene line's map of what the rain does not reach (RS ADR-0066), four texels: (its middle, cm; 1 = there is one), then its
     *  three rows (PackRainCover). */
    inline constexpr int32 RainCoverTexel = ShineDirectionTexel + (SkyDirectionEntries + 3) / 4;

    /** What an object's row reads with a mark on it: the shader rounds the row, so a mark changes the row for no sensor. A quarter:
     *  it moved within the kept times (RS ADR-0059), and only a line with a memory looks at it. An eighth: it moved since the rain
     *  cover was drawn (RS ADR-0066), and only a wet line looks at it. Both: three eighths.
     *  NOTE: on the object, not in its value line: a line is shared by every object of its value set. */
    inline constexpr float MovedMark = 0.25f, MovedUnderRainMark = 0.125f;

    /** One line of the values picture. */
    struct FLine
    {
        float V[LineFloats] = {};
    };

    /**
     * Pack one value set.
     * @param ReadScalar  Returns the value set's scalar of that name (the pass instance's value, or its parent's
     *                    default where the instance sets none).
     * @return The line: the scalars at their positions, the written mark at LineWrittenFloat, the rest 0 (no heat
     *         source).
     */
    REALISTICSENSORS_API FLine PackSurfaceLine(TFunctionRef<float(FName)> ReadScalar);

    /**
     * Put a value set's heat sources into its line, as material mode puts them into the set's heat-source texture
     * (UThermalSensor::PushPerActorHeatSourcesToMIDs): source i's (position cm, T K) at texel ScalarTexels + i, its
     * (visibility, 0, 0, 0) at texel ScalarTexels + HeatSourceSlots + i. Sources past HeatSourceSlots are dropped; the
     * line's NumHeatSources scalar says how many the shader reads.
     * @param Line     The line, packed by PackSurfaceLine.
     * @param PosTempK Row 0 of the texture: per source (x, y, z cm, T K).
     * @param Vis      Row 1 of the texture: per source (visibility, 0, 0, 0).
     */
    REALISTICSENSORS_API void PackHeatSources(FLine& Line, TConstArrayView<FLinearColor> PosTempK,
                                              TConstArrayView<FLinearColor> Vis);

    /**
     * Put a value set's absorption detail into its line: how a pixel's own colour shifts the sun it takes up (RS
     * ADR-0058). The texel stays 0, and the thermal side draws as without it, when the strength is not above 0, when a
     * value is not finite, and for a line that is fixed or textured (its IsFixed or bUseThermalTexture scalar is set).
     * @param Line      The line, packed by PackSurfaceLine.
     * @param Slope_C   How much warmer the surface's level would be per unit of absorptivity, °C.
     * @param Strength  The change of absorptivity per unit of luminance: the sensor's strength times the material's own
     *                  multiplier.
     * @param Limit     The largest change of absorptivity either way.
     */
    REALISTICSENSORS_API void PackAbsorptionDetail(FLine& Line, float Slope_C, float Strength, float Limit);

    /**
     * Put a value set's remembered sun into its line (RS ADR-0059): its sun pattern is then
     * alpha * (sum over k of Gains[k] * saturate(N.Sun_k) * Shadow_k + TailGain * saturate(N.Sun_oldest) * the largest
     * Shadow_k of the past suns that were up - MeanSum) instead of this instant's. A line that is fixed or textured stays
     * as it is, and so does one with a value that is not finite.
     * @param Line      The line, its heat sources already in.
     * @param Gains     Per kept time, now first: its weight times the solar gain and the sun's visibility of that time,
     *                  °C per unit of absorptivity; at most MaxSuns.
     * @param TailGain  The same of the time before the oldest one.
     * @param MeanSum   The sum of each gain times the pattern's mean at that time.
     */
    REALISTICSENSORS_API void PackSunMemory(FLine& Line, TConstArrayView<float> Gains, float TailGain, float MeanSum);

    /** A surface where rain wets it, beside the dry one its line's other values are (RS ADR-0066). Pixel by pixel the thermal side goes
     *  from one to the other by how much of the rain gets there. */
    struct FWetSurface
    {
        /** The share of it that is wet, 0..1. */
        float Share = 0.0f;
        /** Its temperature less the dry surface's, °C. */
        float LessDry_C = 0.0f;
        /** What the dry surface's sun pattern is multiplied by: the wet one is darker, and gives more of its heat away. */
        float GainFactor = 1.0f;
        /** Its AbsorptionSlope_C for the absorption detail, °C per unit of the DRY surface's absorptivity, which a pixel's own colour
         *  is counted in: a film darkens a dark pixel less than a light one. */
        float AbsorptionSlope_C = 0.0f;
        /** What the dry sun pattern of a unit of absorptivity is multiplied by for that colour. Not GainFactor: that is the ratio of
         *  what the two surfaces take up, this one is how it changes with the dry one's absorptivity. */
        float ColourGainFactor = 1.0f;
    };

    /**
     * Put a value set's wet surface into its line. A line that was never written stays as it is, and so does one with a value that is
     * not finite.
     * @param Line  The line, its heat sources and its remembered sun already in.
     * @param Wet   The surface.
     */
    REALISTICSENSORS_API void PackWetSurface(FLine& Line, const FWetSurface& Wet);

    /** FPastSun::Slot of a sun that was up and has no square to read. With a gain of 0 the live map stands for it, its weight
     *  in the live gain; with a gain nothing was seen then, and the live shadow stands in, no deeper than the instant one. */
    inline constexpr int32 LiveSlot = -1;
    /** FPastSun::Slot of a sun that was down: it says nothing of what was lit. */
    inline constexpr int32 NoSunSlot = -2;

    /** One past sun, as the scene line holds it. */
    struct FPastSun
    {
        FVector SunToward = FVector::UpVector;
        /** Its square of the table, LiveSlot or NoSunSlot. */
        int32 Slot = LiveSlot;
        FVector Center = FVector::ZeroVector, Right = FVector::RightVector, Up = FVector::UpVector, Forward = FVector::ForwardVector;
    };

    /**
     * Put the past suns into the scene line. Sun k (kept time k + 1) takes the texels from PastSunTexel + 1 + 4k: three
     * rows that turn a world position, counted from the first sun's centre, into a texel of its square of the table (x,
     * y) and the depth to compare with (cm, the bias already taken off), then (the unit vector toward the sun, its Slot).
     * @param Line         The scene line.
     * @param Suns         The past suns, the newest first; at most MaxSuns - 1.
     * @param Width_cm     The side of every map's footprint.
     * @param BackDist_cm  How far up-sun of its centre a map's depth starts.
     * @param TileTexels   The side of one square, texels.
     */
    REALISTICSENSORS_API void PackPastSuns(FLine& Line, TConstArrayView<FPastSun> Suns, double Width_cm,
                                           double BackDist_cm, int32 TileTexels);

    /**
     * Put the map of what the rain does not reach into the scene line: its middle, then three rows as a past sun's, for a world
     * position counted from that middle.
     * @param Line         The scene line.
     * @param Center       The middle of its footprint.
     * @param Right        The picture's right, a unit vector.
     * @param Up           The picture's up.
     * @param Forward      The way it looks: down.
     * @param Width_cm     The side of its footprint.
     * @param BackDist_cm  How far above its middle its depth starts.
     * @param TileTexels   The side of its square, texels.
     */
    REALISTICSENSORS_API void PackRainCover(FLine& Line, const FVector& Center, const FVector& Right, const FVector& Up,
                                            const FVector& Forward, double Width_cm, double BackDist_cm, int32 TileTexels);

    /** What a mirroring surface can reflect in one picture (RS ADR-0060): each value is a radiance's place between the
     *  picture's coldest (0) and warmest (1) surroundings, linear in radiance (RS::Thermal::ResolveShine). */
    struct FShineValues
    {
        /** FThermalConfig::ShineStrength in force; 0: no surface mirrors, and the rest is not packed. */
        float Strength = 0.0f;
        float Ground = 0.0f;
        /** The part of the sky a surface leaning by j * TiltTableStepDeg sees (RS ADR-0032). */
        float SkyByTilt[TiltTableEntries] = {};
        /** The sky in the direction j * SkyDirectionStepDeg above the horizon. */
        float SkyByDirection[SkyDirectionEntries] = {};
        /** The radiances of place 0 and 1, in the sensor's radiance model's units; ReflectedWarm 0: not worked out yet. */
        float ReflectedCold = 0.0f;
        float ReflectedWarm = 0.0f;
        /** The place where a pixel's stored one bends, for something hot around (Mirror::WarmEnd); 1: nowhere. The values here
         *  and the list's are never bent. */
        float ReflectedKnee = 1.0f;
        /** The first line of the list of what stands around (FirstMirrorLine), RaysLine: rays find it, 0: a mirror shows sky and ground
         *  alone. */
        int32 NeighbourLine = 0;
        /** A pixel whose reflected place no neighbour could change by more than this does not search the list. */
        float NeighbourLeast = 0.0f;
        /** The environment, ground and spectral band all of it was worked out from: it holds until one of them changes. */
        float From[8] = {};
    };

    /** The scene-wide values the thermal side reads. */
    struct FSceneValues
    {
        FLinearColor SunDirectionToward = FLinearColor::Transparent;   // xyz used
        float SunVisibility    = 0.0f;
        float SunShadowEnabled = 0.0f;
        float EmitMaterialId   = 0.0f;   // 1 while the id pass draws, else 0
        FLinearColor SunShadowCenter   = FLinearColor::Transparent;
        FLinearColor SunShadowRight    = FLinearColor::Transparent;
        FLinearColor SunShadowUp       = FLinearColor::Transparent;
        FLinearColor SunShadowForward  = FLinearColor::Transparent;
        FLinearColor SunShadowParams   = FLinearColor::Transparent;
        FLinearColor SunShadowBias     = FLinearColor::Transparent;
        // The terrain's values (UThermalSensor::ComputeLandscapePassValues): a landscape's material reads
        // them through MF_ThermalScene, one terrain per world (the landscape's one level).
        float LandBaseT_C       = 0.0f;
        float LandSolarGain_C   = 0.0f;
        float LandSkyView       = 0.0f;
        float LandPatternMean   = 0.0f;
        /** The weather picture's world rectangle (Land_EnvFieldMin, Land_EnvFieldSize: x, y used). */
        FVector2f LandEnvFieldMin  = FVector2f::ZeroVector;
        FVector2f LandEnvFieldSize = FVector2f::ZeroVector;
        float LandEnvFieldActive = 0.0f;
        FShineValues Shine;
    };

    /**
     * Pack the scene line (line 0). Layout, texel by texel: 0 = (SunDirectionToward.xyz, SunVisibility);
     * 1 = (SunShadowEnabled, EmitMaterialId, Shine.Strength, 1 = written); 2..7 = SunShadowCenter, Right, Up, Forward, Params, Bias;
     * 8 = (LandBaseT_C, LandSolarGain_C, LandSkyView, LandPatternMean); 9 = (LandEnvFieldMin.xy, LandEnvFieldSize.xy);
     * 10 = (LandEnvFieldActive, 0, 0, 0); from ShineTexel on, the surroundings, 0 unless Shine.Strength is above 0 and
     * the id pass is not the one drawn (its strength is then packed as 0 too). The past suns (PackPastSuns) and the rain cover
     * (PackRainCover) are put in after it. MF_ThermalScene (Content/Python/thermal_scene_build.py) reads these
     * positions.
     * @param Scene  The scene-wide values of this capture.
     * @return The scene line.
     */
    REALISTICSENSORS_API FLine PackSceneLine(const FSceneValues& Scene);

    /**
     * Put the surroundings into the scene line, over any it holds: PackSceneLine does it, and once more a sensor whose list of
     * neighbours moved the ends of their scale.
     * @param Line   The scene line's floats, LineFloats of them.
     * @param Shine  The surroundings; its Strength is not written here.
     */
    REALISTICSENSORS_API void PackSurroundings(TArrayView<float> Line, const FShineValues& Shine);

    /**
     * The weight one post-process volume has at a view, as the engine's blend computes it (UWorld.cpp,
     * DoPostProcessVolume): an unbound volume has its blend weight; a bound one has it inside, fades to 0 at
     * BlendRadius outside, and has 0 beyond. A volume adds to the view only above 0 (FSceneView::
     * OverridePostProcessSettings returns at 0), and then its user flags are SET, not blended (SET_PP).
     * @param bEnabled         The volume is enabled.
     * @param bUnbound         The volume covers the whole world.
     * @param BlendWeight      Its blend weight (clamped to [0, 1], as the engine does).
     * @param BlendRadius      Its blend radius, cm.
     * @param DistanceToPoint  What EncompassesPoint gave for the view's location: 0 inside, the distance outside, below
     *                         0 for a volume that cannot tell. Not read for an unbound volume.
     * @return The weight, [0, 1].
     */
    REALISTICSENSORS_API float VolumeWeightAt(bool bEnabled, bool bUnbound, float BlendWeight, float BlendRadius,
                                              float DistanceToPoint);

    /**
     * The user flags the thermal capture's view carries: the flags the view would have without it (the capture's own,
     * which the engine applies after the volumes, when it overrides them at a weight above 0; else the volumes'), with
     * the thermal bit added. The other bits are never changed: a level's own use of them stays.
     * @param VolumeFlags     The flags the volumes give the view (0 with none).
     * @param bCaptureOverrides  The capture's own settings override the user flags.
     * @param CaptureFlags    The capture's own user flags.
     * @param CaptureWeight   The capture's post-process blend weight.
     * @param Bit             The thermal bit, [0, 30].
     * @return The flags to set on the capture for its thermal pass.
     */
    REALISTICSENSORS_API int32 BranchViewUserFlags(int32 VolumeFlags, bool bCaptureOverrides, int32 CaptureFlags,
                                                   float CaptureWeight, int32 Bit);

    /** Which list the branch capture draws by. Its own hidden lists (HiddenComponents, HiddenActors) hide in each. */
    enum class ECaptureList : uint8
    {
        /** Every primitive of the scene except the ones the resolve kept off its drawn list (PRM_LegacySceneCapture, the
         *  resolve's hidden list added to the capture's own): an object that has no component, as a world packed by
         *  FastGeo makes them, is drawn. */
        HideKeptOff,
        /** The resolve's drawn list alone (PRM_UseShowOnlyList): with untagged objects hidden, an object that has no
         *  component is untagged and must not be drawn, and only a list keeps it out. */
        DrawnOnly,
        /** The capture's own show-only list narrowed to the resolve's drawn list (PRM_UseShowOnlyList). */
        OwnShowOnlyNarrowed,
    };

    /**
     * The list the branch capture draws by, from the capture's own lists and the untagged fallback.
     * @param bOwnShowOnly   The capture has a show-only list of its own (ShowOnlyComponents or ShowOnlyActors).
     * @param bHideUntagged  The sensor hides untagged objects (EUntaggedFallback::Hide).
     * @return OwnShowOnlyNarrowed with a show-only list of its own, else DrawnOnly when hiding untagged objects, else
     *         HideKeptOff.
     */
    REALISTICSENSORS_API ECaptureList BranchCaptureList(bool bOwnShowOnly, bool bHideUntagged);

    /** A column of an object row: the column and the line it reads. */
    struct FCell
    {
        int32 Column = 0;
        int32 Line   = 0;
        bool operator==(const FCell&) const = default;
    };

    /**
     * One sensor's half of the index picture: the default line of each column (row 0, an object with no number) and,
     * per set of cells an object has, its cells under a key. The ROW that carries a key is the world's (TWorldRows): the
     * sensor builds its index picture from the world's rows and its own cells, so each sensor of a world reads its own
     * lines through the same numbers.
     *
     * One resolve: BeginResolve, SetDefault for each column, KeyFor for each walked object and KeepKey for each object
     * that is not walked but keeps its cells (a hidden one), then EndResolve.
     */
    class REALISTICSENSORS_API FSensorCells
    {
    public:
        /** Start a resolve: no key is held, and row 0's defaults are cleared. Every key keeps its cells. */
        void BeginResolve();

        /**
         * Set row 0's line for a column: what an object with no number draws through a material of that column.
         * @param Column  The column, [0, IndexColumns).
         * @param Line    The line, >= 1; 0 leaves the cell empty (background).
         */
        void SetDefault(int32 Column, int32 Line);

        /**
         * The key of one object's cells, held for this resolve.
         * @param Cells  The object's cells: one per material slot (several slots may share a column). Cells whose
         *               column is outside [0, IndexColumns) are skipped.
         * @param bOutConflict  Set when two of Cells name the same column with different lines (the first is kept:
         *                      one row cannot carry both).
         * @return Empty when every cell equals its column's default (the object needs no number); else the key of this
         *         set of cells (equal for every object that has the same set). It names only the columns the object
         *         named: a column it never named reads the column's default.
         */
        FString KeyFor(TConstArrayView<FCell> Cells, bool& bOutConflict);

        /**
         * Keep a key an earlier resolve made, for an object this resolve does not walk: it stays held, with its cells.
         * @param Key  The key the object had.
         * @return True when the key is known (now held); false for an empty or unknown key: the object needs no number.
         */
        bool KeepKey(const FString& Key);

        /** End a resolve: every key no object held since BeginResolve is forgotten. */
        void EndResolve();

        /**
         * The value sets' lines that row 0 or a held key reads.
         * @return TableRows flags, true at each line read (false at the scene line, the neighbours' and every heat line).
         */
        TArray<bool> LinesRead() const;

        /** @return The keys held. */
        int32 NumKeys() const { return CellsOfKey.Num(); }

        /**
         * The whole index picture, row-major: IndexColumns numbers per row, TableRows rows. Row r reads the cells of the
         * key RowKey(r) gives; a row with no key of this sensor (free, or another sensor's object only) and every column
         * a key never named read the column's default, so an object drawn through another material of its own keeps
         * its kind's values, and an object carrying a stale number draws its kind's values, never another object's.
         * @param RowKey  This sensor's key on a row, or null.
         * @return The texels, IndexColumns * TableRows of them.
         */
        TArray<float> BuildTexels(TFunctionRef<const FString*(int32 Row)> RowKey) const;

    private:
        int32 Defaults[IndexColumns] = {};
        /** Each key's cells by column (INDEX_NONE = not named: the column's default). */
        TMap<FString, TArray<int32>> CellsOfKey;
        /** The keys held in this resolve. */
        TSet<FString> Held;
    };

    /**
     * The object rows of one world, shared by every material-mode sensor of it. An object carries ONE number for the whole
     * world (custom primitive data), so a row stands for the object's key in every sensor at once: objects that every
     * sensor gives equal cells share a row; an object one sensor tells apart from another gets its own. A row stays with
     * its set of keys while an object holds it and is handed out again only after; new rows take the lowest free number,
     * in the order objects arrive, so the same world walked the same way gets the same rows.
     *
     * Each sensor hands in its view after its own resolve (SetSensor) and leaves at its teardown (RemoveSensor); the next
     * Recompute gives the rows that changed, to be written on the objects.
     * @tparam ObjectKey  How an object is named (hashable, comparable).
     * @tparam SensorKey  How a sensor is named (hashable, comparable).
     */
    template <typename ObjectKey, typename SensorKey>
    class TWorldRows
    {
    public:
        /**
         * One sensor's view of the objects, replacing its last.
         * @param Sensor      The sensor.
         * @param KeyOfObject Per object, the key of its cells for this sensor (FSensorCells::KeyFor; empty: its kind's
         *                    values). An object left out has no number from this sensor.
         */
        void SetSensor(const SensorKey& Sensor, TMap<ObjectKey, FString>&& KeyOfObject)
        {
            FSensor* Found = Sensors.FindByPredicate([&Sensor](const FSensor& S) { return S.Key == Sensor; });
            if (!Found)
            {
                Found = &Sensors.AddDefaulted_GetRef();
                Found->Key = Sensor;
                Found->Serial = NextSerial++;
            }
            Found->KeyOfObject = MoveTemp(KeyOfObject);
            bDirty = true;
        }

        /** A sensor leaves: its keys no longer count. @param Sensor  The sensor. */
        void RemoveSensor(const SensorKey& Sensor)
        {
            bDirty |= Sensors.RemoveAll([&Sensor](const FSensor& S) { return S.Key == Sensor; }) > 0;
        }

        /** @return True when no sensor is in the world. */
        bool IsEmpty() const { return Sensors.Num() == 0; }

        /** @return True when a sensor's view changed since the last Recompute. */
        bool IsDirty() const { return bDirty; }

        /**
         * The key a sensor last gave an object.
         * @param Sensor  The sensor.
         * @param Object  The object.
         * @return The key, or null when the sensor gave it none.
         */
        const FString* SensorKeyOf(const SensorKey& Sensor, const ObjectKey& Object) const
        {
            const FSensor* S = Sensors.FindByPredicate([&Sensor](const FSensor& X) { return X.Key == Sensor; });
            return S ? S->KeyOfObject.Find(Object) : nullptr;
        }

        /**
         * Hand out the rows for the sensors' views.
         * @param OutChanged  Each object whose row is not the one the last Recompute gave it, with its new row (0: no
         *                    number, its kind's values in every sensor).
         * @return The objects that found no row left (the table is full): they take row 0.
         */
        int32 Recompute(TArray<TPair<ObjectKey, int32>>& OutChanged)
        {
            bDirty = false;
            // Each object's key in the world: its sensors' keys, each named by the sensor's serial (stable while the
            // sensor stays, so one sensor leaving changes only the keys it took part in). Written once per different key, not
            // once per object: a city has tens of thousands of objects and some hundred keys.
            TArray<FString> Keys;
            TMap<ObjectKey, int32> Joined;   // each object's place in Keys, in the order objects arrive
            for (const FSensor& S : Sensors)
            {
                TMap<FString, int32> AloneOf;              // the place of a key of this sensor alone
                TMap<TPair<int32, int32>, int32> BothOf;   // the place of an earlier sensors' key with one of this
                for (const TPair<ObjectKey, FString>& Pair : S.KeyOfObject)
                {
                    if (Pair.Value.IsEmpty()) { continue; }
                    const int32* Alone = AloneOf.Find(Pair.Value);
                    if (!Alone) { Alone = &AloneOf.Add(Pair.Value, Keys.Add(FString::Printf(TEXT("%d=%s|"), S.Serial, *Pair.Value))); }
                    int32& Place = Joined.FindOrAdd(Pair.Key, INDEX_NONE);
                    if (Place == INDEX_NONE)
                    {
                        Place = *Alone;
                        continue;
                    }
                    const TPair<int32, int32> Both(Place, *Alone);
                    const int32* Found = BothOf.Find(Both);
                    if (!Found)
                    {
                        FString Key = Keys[Both.Key] + Keys[Both.Value];
                        Found = &BothOf.Add(Both, Keys.Add(MoveTemp(Key)));
                    }
                    Place = *Found;
                }
            }
            TArray<int32> RowOfKey;   // by place in Keys; 0: none yet
            RowOfKey.Init(0, Keys.Num());
            for (TPair<FString, int32>& Pair : RowOfJoined) { HeldRows[Pair.Value - 1] = false; }
            for (const TPair<ObjectKey, int32>& Pair : Joined)
            {
                int32& Row = RowOfKey[Pair.Value];
                if (Row != 0) { continue; }
                const int32* Found = RowOfJoined.Find(Keys[Pair.Value]);
                Row = Found ? *Found : INDEX_NONE;
                if (Found) { HeldRows[Row - 1] = true; }
            }
            // Free every row no object holds now, then give each new key the lowest free row.
            for (auto It = RowOfJoined.CreateIterator(); It; ++It)
            {
                if (HeldRows[It.Value() - 1]) { continue; }
                JoinedOfRow[It.Value() - 1].Reset();
                FreeRows.Add(It.Value());
                It.RemoveCurrent();
            }
            FreeRows.Sort();
            int32 Full = 0;
            TMap<ObjectKey, int32> NewRowOf;
            NewRowOf.Reserve(Joined.Num());
            for (const TPair<ObjectKey, int32>& Pair : Joined)
            {
                int32& Row = RowOfKey[Pair.Value];
                if (Row == INDEX_NONE && (FreeRows.Num() > 0 || 1 + JoinedOfRow.Num() < TableRows))
                {
                    if (FreeRows.Num() > 0)
                    {
                        Row = FreeRows[0];
                        FreeRows.RemoveAt(0);
                    }
                    else
                    {
                        JoinedOfRow.AddDefaulted();
                        HeldRows.Add(false);
                        Row = JoinedOfRow.Num();   // row 0 is the defaults' own
                    }
                    JoinedOfRow[Row - 1] = Keys[Pair.Value];
                    HeldRows[Row - 1] = true;
                    RowOfJoined.Add(Keys[Pair.Value], Row);
                }
                if (Row > 0) { NewRowOf.Add(Pair.Key, Row); }
                else { ++Full; }
            }
            for (const TPair<ObjectKey, int32>& Pair : NewRowOf)
            {
                const int32* Old = RowOf.Find(Pair.Key);
                if (!Old || *Old != Pair.Value) { OutChanged.Emplace(Pair.Key, Pair.Value); }
            }
            for (const TPair<ObjectKey, int32>& Pair : RowOf)
            {
                if (!NewRowOf.Contains(Pair.Key)) { OutChanged.Emplace(Pair.Key, 0); }
            }
            RowOf = MoveTemp(NewRowOf);
            ++Generation;
            return Full;
        }

        /** @param Object  The object. @return The row the last Recompute gave it (0: none). */
        int32 RowOfObject(const ObjectKey& Object) const
        {
            const int32* Row = RowOf.Find(Object);
            return Row ? *Row : 0;
        }

        /**
         * A sensor's key on a row: what that sensor's index picture puts there (FSensorCells::BuildTexels).
         * @param Row     The row.
         * @param Sensor  The sensor.
         * @return The key, or null when the row is free or holds no key of this sensor (it reads the defaults there).
         */
        const FString* SensorKeyOfRow(int32 Row, const SensorKey& Sensor) const
        {
            if (Row < 1 || Row > JoinedOfRow.Num() || JoinedOfRow[Row - 1].IsEmpty()) { return nullptr; }
            const FSensor* S = Sensors.FindByPredicate([&Sensor](const FSensor& X) { return X.Key == Sensor; });
            if (!S) { return nullptr; }
            // The row's key is "<serial>=<key>|" per sensor: this sensor's part.
            const FString Prefix = FString::Printf(TEXT("%d="), S->Serial);
            const FString& J = JoinedOfRow[Row - 1];
            int32 Start = 0;
            while (Start < J.Len())
            {
                int32 End = J.Find(TEXT("|"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Start);
                if (End == INDEX_NONE) { End = J.Len(); }
                if (J.Mid(Start, Prefix.Len()) == Prefix)
                {
                    Scratch = J.Mid(Start + Prefix.Len(), End - Start - Prefix.Len());
                    return &Scratch;
                }
                Start = End + 1;
            }
            return nullptr;
        }

        /** @return The rows in use, row 0 included. */
        int32 NumRows() const { return 1 + RowOfJoined.Num(); }

        /** @return A number that changes at every Recompute: a sensor rebuilds its index picture when it moved. */
        uint32 GetGeneration() const { return Generation; }

    private:
        struct FSensor
        {
            SensorKey Key;
            int32 Serial = 0;
            TMap<ObjectKey, FString> KeyOfObject;
        };
        TArray<FSensor> Sensors;
        int32 NextSerial = 1;
        bool bDirty = false;
        uint32 Generation = 0;
        /** Row r's world key at r - 1 (empty for a free row). */
        TArray<FString> JoinedOfRow;
        /** Whether row r is held, at r - 1 (during Recompute). */
        TArray<bool> HeldRows;
        TMap<FString, int32> RowOfJoined;
        TArray<int32> FreeRows;
        TMap<ObjectKey, int32> RowOf;
        /** SensorKeyOfRow's answer (one row is asked at a time). */
        mutable FString Scratch;
    };
}
