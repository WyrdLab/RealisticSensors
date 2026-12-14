// ThermalBranchTable.h — the table that branch mode's thermal side reads, as pure functions.
//
// Branch mode swaps no material: the scene's own materials carry a switch (MF_SensorSwitch) and a thermal side
// (MF_ThermalSide, Shaders/Private/ThermalSide.ush), which the thermal capture turns on with a bit of its own view's
// post-process user flags. The thermal side reads every per-surface value from two render target assets of the plugin,
// written by the sensor:
//
//   the INDEX picture  (R32F, IndexColumns x TableRows): cell (column, row) = the number of a line of the values
//                      picture, 0 = no line (the pixel draws as background). The ROW is one number on each object
//                      (custom primitive data, URsThermalBranchSettings::RowSlot); row 0 = no number, the line of the
//                      material's kind. The COLUMN is a scalar parameter of the material (ColumnParameterName): 0 for
//                      a material of no library type, 1 + i for library type i.
//   the VALUES picture (RGBA32F, LineTexels x TableRows): line 0 is the SCENE line (sun, cast-shadow map, the id
//                      pass's switch); every other line is one value set, the scalars one pass instance of material
//                      mode holds, at the positions SurfaceScalarNames gives.
//
// One rule, one place: the sensor packs with these functions, the shader reads the same positions (ThermalSide.ush
// names them again; a change here is a change there), and the automation tests call them on synthetic values.
#pragma once

#include "CoreMinimal.h"

namespace RS::Thermal::Branch
{
    /** Texels (RGBA, 4 floats each) of one line of the values picture. */
    inline constexpr int32 LineTexels = 8;
    /** Floats of one line. */
    inline constexpr int32 LineFloats = LineTexels * 4;
    /** Columns of the index picture: column 0 = no library type, 1 + i = library type i. */
    inline constexpr int32 IndexColumns = 64;
    /** Rows of both pictures: object rows of the index, lines of the values. */
    inline constexpr int32 TableRows = 4096;
    /** The scene line's number in the values picture; value sets are lines 1 and up. */
    inline constexpr int32 SceneLine = 0;

    /** The material's scalar parameter that names its column (written by the scene tool).
     *  @return "ThermalColumn". */
    REALISTICSENSORS_API FName ColumnParameterName();

    /**
     * The per-surface scalars a line holds, in line order: scalar k sits in texel k / 4, channel k % 4.
     * They are M_ThermalPass's scalar parameters, read from the pass instance a line stands for.
     * @return The names, 24 of them (texels 0 to 5).
     */
    REALISTICSENSORS_API const TArray<FName>& SurfaceScalarNames();

    /** Float index, in a line, of the "this line is written" mark (1). A line that reads 0 there was never written. */
    inline constexpr int32 LineWrittenFloat = 24;

    /** One line of the values picture. */
    struct FLine
    {
        float V[LineFloats] = {};
    };

    /**
     * Pack one value set.
     * @param ReadScalar  Returns the value set's scalar of that name (the pass instance's value, or its parent's
     *                    default where the instance sets none).
     * @return The line: the scalars at their positions, the written mark at LineWrittenFloat, the rest 0.
     */
    REALISTICSENSORS_API FLine PackSurfaceLine(TFunctionRef<float(FName)> ReadScalar);

    /** The scene-wide values the thermal side reads (M_ThermalPass reads them from MPC_ThermalScene). */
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
    };

    /**
     * Pack the scene line (line 0). Layout, texel by texel: 0 = (SunDirectionToward.xyz, SunVisibility);
     * 1 = (SunShadowEnabled, EmitMaterialId, 0, 1 = written); 2..7 = SunShadowCenter, Right, Up, Forward, Params, Bias.
     * @param Scene  The scene-wide values of this capture.
     * @return The scene line.
     */
    REALISTICSENSORS_API FLine PackSceneLine(const FSceneValues& Scene);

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
     * The user flags the branch capture's view carries: the flags the view would have without it (the capture's own,
     * which the engine applies after the volumes, when it overrides them at a weight above 0; else the volumes'), with
     * the thermal bit added or taken out. The other bits are never changed: a level's own use of them stays.
     * @param VolumeFlags     The flags the volumes give the view (0 with none).
     * @param bCaptureOverrides  The capture's own settings override the user flags.
     * @param CaptureFlags    The capture's own user flags.
     * @param CaptureWeight   The capture's post-process blend weight.
     * @param Bit             The thermal bit, [0, 30].
     * @param bOn             True adds the bit, false takes it out.
     * @return The flags to set on the capture for its thermal pass.
     */
    REALISTICSENSORS_API int32 BranchViewUserFlags(int32 VolumeFlags, bool bCaptureOverrides, int32 CaptureFlags,
                                                   float CaptureWeight, int32 Bit, bool bOn);

    /** A column of an object row: the column and the line it reads. */
    struct FCell
    {
        int32 Column = 0;
        int32 Line   = 0;
    };

    /**
     * The index picture, kept across resolves: the default line of each column (row 0) and one row per distinct set of
     * cells. A row belongs to the components that hold it: it keeps its cells, and its number is never handed to another
     * set of cells, until a resolve ends with no component holding it. So a component that a resolve does not walk (a
     * hidden one) keeps drawing its own values, never another object's. Rows are handed out in the order objects are
     * added, lowest free number first, so the same scene walked the same way gets the same rows.
     *
     * One resolve: BeginResolve, SetDefault for each column, RowFor for each walked component and KeepRow for each
     * component that is not walked but keeps its number, then EndResolve.
     */
    class REALISTICSENSORS_API FIndexBuilder
    {
    public:
        /** Start a resolve: no row is held, and row 0's defaults are cleared. Every row keeps its cells. */
        void BeginResolve();

        /**
         * Set row 0's line for a column: what an object with no number draws through a material of that column.
         * @param Column  The column, [0, IndexColumns).
         * @param Line    The line, >= 1; 0 leaves the cell empty (background).
         */
        void SetDefault(int32 Column, int32 Line);

        /**
         * The row one object takes, held for this resolve.
         * @param Cells  The object's cells: one per material slot (several slots may share a column). Cells whose
         *               column is outside [0, IndexColumns) are skipped.
         * @param bOutConflict  Set when two of Cells name the same column with different lines (the first is kept:
         *                      one row cannot carry both).
         * @return 0 when every cell equals its column's default (the object needs no number); else the row of this
         *         set of cells (shared with every object that has the same set), or INDEX_NONE when the table has no
         *         row left.
         */
        int32 RowFor(TConstArrayView<FCell> Cells, bool& bOutConflict);

        /**
         * Keep a row an earlier resolve handed out, for a component this resolve does not walk: it stays held, with
         * its cells unchanged.
         * @param Row  The row the component carries.
         * @return True when the row is in use (now held); false for row 0, a row out of range or a free row: the
         *         component should go back to row 0.
         */
        bool KeepRow(int32 Row);

        /** End a resolve: every row no component held since BeginResolve is freed (its number can be handed out
         *  again, and it reads the defaults). */
        void EndResolve();

        /**
         * The lines row 0 or a row in use reads.
         * @return TableRows flags, true at each line read (index 0, the scene line, is false).
         */
        TArray<bool> LinesRead() const;

        /** @return The rows in use, row 0 included. */
        int32 NumRows() const { return 1 + NumUsed; }

        /**
         * The whole index picture, row-major: IndexColumns floats per row, TableRows rows. A row's columns that the
         * row's objects never named read the column's default, so an object drawn through another material of its own
         * keeps its kind's values; so does every free row.
         * @return The texels, IndexColumns * TableRows of them.
         */
        TArray<float> BuildTexels() const;

    private:
        int32 Defaults[IndexColumns] = {};
        /** Row r's cells by column at r - 1 (INDEX_NONE = not named: the column's default); empty = a free row. */
        TArray<TArray<int32>> Rows;
        /** Row r's key at r - 1 (empty for a free row). */
        TArray<FString> RowKeys;
        /** Whether row r is held in this resolve, at r - 1. */
        TArray<bool> Held;
        /** Free row numbers, ascending. */
        TArray<int32> FreeRows;
        int32 NumUsed = 0;
        TMap<FString, int32> RowOfKey;
    };
}
