// ThermalBranchTable.cpp — see Thermal/ThermalBranchTable.h.
#include "Thermal/ThermalBranchTable.h"

namespace RS::Thermal::Branch
{
    FName ColumnParameterName()
    {
        static const FName Name(TEXT("ThermalColumn"));
        return Name;
    }

    FName ColourMeanParameterName()
    {
        static const FName Name(TEXT("ThermalColourMean"));
        return Name;
    }

    const TArray<FName>& SurfaceScalarNames()
    {
        // NOTE: ThermalSide.ush reads these by position (texel k / 4, channel k % 4). Change both together.
        static const TArray<FName> Names = {
            // texel 0
            TEXT("Emissivity"), TEXT("SolarAbsorptivity"), TEXT("FixedTemperature_C"), TEXT("IsFixed"),
            // texel 1
            TEXT("BaseT_C"), TEXT("SolarGain_C"), TEXT("SkyOpenness"), TEXT("PatternMean"),
            // texel 2
            TEXT("CurvatureGain"), TEXT("NoiseScale"), TEXT("NoiseAmplitude_C"), TEXT("SurfaceVariationStrength"),
            // texel 3
            TEXT("bUseThermalTexture"), TEXT("ThermalTexMin_C"), TEXT("ThermalTexMax_C"), TEXT("ThermalTexOffset_C"),
            // texel 4
            TEXT("NumHeatSources"), TEXT("KGain"), TEXT("DMin"), TEXT("HeatSrcRefContribution_C"),
            // texel 5
            TEXT("MaterialTypeId"), TEXT("bEmitMaterialId"),
        };
        return Names;
    }

    FLine PackSurfaceLine(TFunctionRef<float(FName)> ReadScalar)
    {
        static_assert(LineWrittenFloat < LineFloats, "the written mark is inside the line");
        FLine Line;
        const TArray<FName>& Names = SurfaceScalarNames();
        check(Names.Num() <= LineWetColourFloat && LineWetColourFloat < LineWrittenFloat);
        for (int32 k = 0; k < Names.Num(); ++k)
        {
            Line.V[k] = ReadScalar(Names[k]);
        }
        Line.V[LineWrittenFloat] = 1.0f;
        return Line;
    }

    void PackHeatSources(FLine& Line, TConstArrayView<FLinearColor> PosTempK, TConstArrayView<FLinearColor> Vis)
    {
        auto Put = [&Line](int32 Texel, const FLinearColor& C)
        {
            Line.V[Texel * 4 + 0] = C.R;
            Line.V[Texel * 4 + 1] = C.G;
            Line.V[Texel * 4 + 2] = C.B;
            Line.V[Texel * 4 + 3] = C.A;
        };
        for (int32 i = 0; i < HeatSourceSlots; ++i)
        {
            Put(ScalarTexels + i, PosTempK.IsValidIndex(i) ? PosTempK[i] : FLinearColor::Transparent);
            Put(ScalarTexels + HeatSourceSlots + i, Vis.IsValidIndex(i) ? Vis[i] : FLinearColor::Transparent);
        }
    }

    void PackAbsorptionDetail(FLine& Line, const float Slope_C, const float Strength, const float Limit)
    {
        static_assert(AbsorptionDetailTexel < ScalarTexels && AbsorptionDetailTexel * 4 > LineWrittenFloat,
                      "a texel of its own, after the written mark and before the heat sources");
        const TArray<FName>& Names = SurfaceScalarNames();
        const int32 Fixed = Names.IndexOfByKey(FName(TEXT("IsFixed")));
        const int32 Textured = Names.IndexOfByKey(FName(TEXT("bUseThermalTexture")));
        if (Line.V[Fixed] != 0.0f || Line.V[Textured] != 0.0f) { return; }   // its temperature is given, not solved
        if (!(Strength > 0.0f) || !FMath::IsFinite(Strength) || !FMath::IsFinite(Slope_C) || !(Limit > 0.0f)) { return; }
        Line.V[AbsorptionDetailTexel * 4 + 0] = Slope_C;
        Line.V[AbsorptionDetailTexel * 4 + 1] = Strength;
        Line.V[AbsorptionDetailTexel * 4 + 2] = FMath::Min(Limit, 1.0f);
    }

    void PackSunMemory(FLine& Line, TConstArrayView<float> Gains, const float TailGain, const float MeanSum)
    {
        static_assert(LineMemoryTailFloat < AbsorptionDetailTexel * 4, "beside the written mark");
        static_assert((MaxSuns + 2) / 3 <= HeatSourceSlots, "the gains lie beside the visibilities");
        const TArray<FName>& Names = SurfaceScalarNames();
        const int32 Fixed = Names.IndexOfByKey(FName(TEXT("IsFixed")));
        const int32 Textured = Names.IndexOfByKey(FName(TEXT("bUseThermalTexture")));
        if (Line.V[Fixed] != 0.0f || Line.V[Textured] != 0.0f) { return; }   // its temperature is given, not solved
        check(Gains.Num() <= MaxSuns);
        for (const float Gain : Gains) { if (!FMath::IsFinite(Gain)) { return; } }
        if (!FMath::IsFinite(MeanSum) || !FMath::IsFinite(TailGain)) { return; }
        for (int32 k = 0; k < Gains.Num(); ++k)
        {
            Line.V[(SunGainTexel + k / 3) * 4 + 1 + k % 3] = Gains[k];
        }
        Line.V[LineMemoryFloat] = 1.0f;
        Line.V[LineMemoryMeanFloat] = MeanSum;
        Line.V[LineMemoryTailFloat] = TailGain;
    }

    namespace
    {
        void PutTexel(FLine& Line, const int32 Texel, const FVector& V, const double W)
        {
            Line.V[Texel * 4 + 0] = static_cast<float>(V.X);
            Line.V[Texel * 4 + 1] = static_cast<float>(V.Y);
            Line.V[Texel * 4 + 2] = static_cast<float>(V.Z);
            Line.V[Texel * 4 + 3] = static_cast<float>(W);
        }

        /** The three rows of a map seen along Forward, from texel First on: a position counted from Origin becomes a texel (x, y) of
         *  its square, and the depth to compare with, cm. */
        void PutMapRows(FLine& Line, const int32 First, const FVector& Origin, const FVector& Center, const FVector& Right,
                        const FVector& Up, const FVector& Forward, const double Width_cm, const double BackDist_cm, const int32 TileTexels)
        {
            const double PerCm = TileTexels / Width_cm;
            // A lookup compares each of its texels with the depth of the surface's own plane there; the texel taken off
            // here is for what is not a plane.
            const double Texel_cm = Width_cm / TileTexels;
            const FVector Off = Origin - Center;
            PutTexel(Line, First + 0, Right * PerCm, FVector::DotProduct(Off, Right) * PerCm + 0.5 * TileTexels);
            PutTexel(Line, First + 1, -Up * PerCm, 0.5 * TileTexels - FVector::DotProduct(Off, Up) * PerCm);
            PutTexel(Line, First + 2, Forward, FVector::DotProduct(Off, Forward) + BackDist_cm - Texel_cm);
        }
    }

    void PackWetSurface(FLine& Line, const FWetSurface& Wet)
    {
        static_assert(WetTexel < ScalarTexels + 2 * HeatSourceSlots, "beside the visibilities, behind the gains");
        if (Line.V[LineWrittenFloat] == 0.0f) { return; }
        if (!FMath::IsFinite(Wet.Share) || !FMath::IsFinite(Wet.LessDry_C) || !FMath::IsFinite(Wet.GainFactor)
            || !FMath::IsFinite(Wet.AbsorptionSlope_C) || !FMath::IsFinite(Wet.ColourGainFactor))
        {
            return;
        }
        Line.V[LineWetFloat] = 1.0f + FMath::Clamp(Wet.Share, 0.0f, 1.0f);
        Line.V[WetTexel * 4 + 1] = Wet.LessDry_C;
        Line.V[WetTexel * 4 + 2] = Wet.GainFactor;
        Line.V[WetTexel * 4 + 3] = Wet.AbsorptionSlope_C;
        Line.V[LineWetColourFloat] = Wet.ColourGainFactor;
    }

    void PackRainCover(FLine& Line, const FVector& Center, const FVector& Right, const FVector& Up, const FVector& Forward,
                       const double Width_cm, const double BackDist_cm, const int32 TileTexels)
    {
        static_assert(RainCoverTexel + 4 <= LineTexels, "the rain cover ends inside the scene line");
        PutTexel(Line, RainCoverTexel, Center, 1.0);
        PutMapRows(Line, RainCoverTexel + 1, Center, Center, Right, Up, Forward, Width_cm, BackDist_cm, TileTexels);
    }

    void PackPastSuns(FLine& Line, TConstArrayView<FPastSun> Suns, const double Width_cm, const double BackDist_cm,
                      const int32 TileTexels)
    {
        static_assert(PastSunTexel + 1 + 4 * (MaxSuns - 1) <= LineTexels, "the past suns end inside the scene line");
        if (Suns.Num() == 0) { return; }
        check(Suns.Num() < MaxSuns);
        const FVector Origin = Suns[0].Center;
        Line.V[PastSunTexel * 4 + 0] = static_cast<float>(Suns.Num());
        Line.V[PastSunTexel * 4 + 1] = static_cast<float>(Origin.X);
        Line.V[PastSunTexel * 4 + 2] = static_cast<float>(Origin.Y);
        Line.V[PastSunTexel * 4 + 3] = static_cast<float>(Origin.Z);
        for (int32 k = 0; k < Suns.Num(); ++k)
        {
            const FPastSun& Sun = Suns[k];
            const int32 First = PastSunTexel + 1 + 4 * k;
            PutMapRows(Line, First, Origin, Sun.Center, Sun.Right, Sun.Up, Sun.Forward, Width_cm, BackDist_cm, TileTexels);
            PutTexel(Line, First + 3, Sun.SunToward, Sun.Slot);
        }
    }

    FLine PackSceneLine(const FSceneValues& Scene)
    {
        FLine Line;
        auto Put = [&Line](int32 Texel, const FLinearColor& C)
        {
            Line.V[Texel * 4 + 0] = C.R;
            Line.V[Texel * 4 + 1] = C.G;
            Line.V[Texel * 4 + 2] = C.B;
            Line.V[Texel * 4 + 3] = C.A;
        };
        Put(0, FLinearColor(Scene.SunDirectionToward.R, Scene.SunDirectionToward.G, Scene.SunDirectionToward.B,
                            Scene.SunVisibility));
        const FShineValues& Shine = Scene.Shine;
        const bool bShine = Shine.Strength > 0.0f && Scene.EmitMaterialId == 0.0f;   // the id picture mirrors nothing
        Put(1, FLinearColor(Scene.SunShadowEnabled, Scene.EmitMaterialId, bShine ? Shine.Strength : 0.0f, 1.0f));
        Put(2, Scene.SunShadowCenter);
        Put(3, Scene.SunShadowRight);
        Put(4, Scene.SunShadowUp);
        Put(5, Scene.SunShadowForward);
        Put(6, Scene.SunShadowParams);
        Put(7, Scene.SunShadowBias);
        Put(8, FLinearColor(Scene.LandBaseT_C, Scene.LandSolarGain_C, Scene.LandSkyView, Scene.LandPatternMean));
        Put(9, FLinearColor(Scene.LandEnvFieldMin.X, Scene.LandEnvFieldMin.Y, Scene.LandEnvFieldSize.X,
                            Scene.LandEnvFieldSize.Y));
        Put(10, FLinearColor(Scene.LandEnvFieldActive, 0.0f, 0.0f, 0.0f));
        if (bShine) { PackSurroundings(Line.V, Shine); }
        return Line;
    }

    void PackSurroundings(TArrayView<float> Line, const FShineValues& Shine)
    {
        static_assert(ShineDirectionTexel + (SkyDirectionEntries + 3) / 4 <= LineTexels,
                      "the surroundings end inside the scene line, after the past suns");
        check(Line.Num() == LineFloats);
        Line[ShineTexel * 4 + 0] = Shine.Ground;
        Line[ShineTexel * 4 + 1] = static_cast<float>(Shine.NeighbourLine);
        Line[ShineTexel * 4 + 2] = Shine.NeighbourLeast;
        Line[ShineTexel * 4 + 3] = Shine.ReflectedKnee;
        FMemory::Memcpy(&Line[ShineTiltTexel * 4], Shine.SkyByTilt, sizeof(Shine.SkyByTilt));
        FMemory::Memcpy(&Line[ShineDirectionTexel * 4], Shine.SkyByDirection, sizeof(Shine.SkyByDirection));
    }

    float VolumeWeightAt(bool bEnabled, bool bUnbound, float BlendWeight, float BlendRadius, float DistanceToPoint)
    {
        if (!bEnabled) { return 0.0f; }
        float Weight = FMath::Clamp(BlendWeight, 0.0f, 1.0f);
        if (bUnbound) { return Weight; }
        if (DistanceToPoint < 0.0f || DistanceToPoint > BlendRadius) { return 0.0f; }   // cannot tell, or outside
        if (BlendRadius >= 1.0f)
        {
            Weight *= 1.0f - DistanceToPoint / BlendRadius;
        }
        return (Weight >= 0.0f && Weight <= 1.0f) ? Weight : 0.0f;   // the engine drops a weight out of range
    }

    int32 BranchViewUserFlags(int32 VolumeFlags, bool bCaptureOverrides, int32 CaptureFlags, float CaptureWeight,
                              int32 Bit)
    {
        const int32 Base = (bCaptureOverrides && CaptureWeight > 0.0f) ? CaptureFlags : VolumeFlags;
        return Base | (1 << FMath::Clamp(Bit, 0, 30));
    }

    ECaptureList BranchCaptureList(bool bOwnShowOnly, bool bHideUntagged)
    {
        if (bOwnShowOnly) { return ECaptureList::OwnShowOnlyNarrowed; }
        return bHideUntagged ? ECaptureList::DrawnOnly : ECaptureList::HideKeptOff;
    }

    void FSensorCells::BeginResolve()
    {
        for (int32 c = 0; c < IndexColumns; ++c) { Defaults[c] = 0; }
        Held.Reset();
    }

    void FSensorCells::SetDefault(int32 Column, int32 Line)
    {
        if (Column >= 0 && Column < IndexColumns)
        {
            Defaults[Column] = FMath::Max(0, Line);
        }
    }

    FString FSensorCells::KeyFor(TConstArrayView<FCell> Cells, bool& bOutConflict)
    {
        bOutConflict = false;
        TArray<int32> ByColumn;
        ByColumn.Init(INDEX_NONE, IndexColumns);
        bool bAllDefault = true;
        for (const FCell& Cell : Cells)
        {
            if (Cell.Column < 0 || Cell.Column >= IndexColumns) { continue; }
            if (ByColumn[Cell.Column] != INDEX_NONE)
            {
                bOutConflict |= ByColumn[Cell.Column] != Cell.Line;
                continue;   // the first slot of a column is kept
            }
            ByColumn[Cell.Column] = Cell.Line;
            bAllDefault &= Cell.Line == Defaults[Cell.Column];
        }
        if (bAllDefault) { return FString(); }

        // The key names only the columns the object named: two objects that agree there share it, and a column neither
        // named reads the default in both.
        FString Key;
        for (int32 c = 0; c < IndexColumns; ++c)
        {
            if (ByColumn[c] != INDEX_NONE) { Key += FString::Printf(TEXT("%d:%d;"), c, ByColumn[c]); }
        }
        if (!CellsOfKey.Contains(Key)) { CellsOfKey.Add(Key, MoveTemp(ByColumn)); }
        Held.Add(Key);
        return Key;
    }

    bool FSensorCells::KeepKey(const FString& Key)
    {
        if (Key.IsEmpty() || !CellsOfKey.Contains(Key)) { return false; }
        Held.Add(Key);
        return true;
    }

    void FSensorCells::EndResolve()
    {
        for (auto It = CellsOfKey.CreateIterator(); It; ++It)
        {
            if (!Held.Contains(It.Key())) { It.RemoveCurrent(); }
        }
    }

    TArray<bool> FSensorCells::LinesRead() const
    {
        TArray<bool> Read;
        Read.Init(false, TableRows);
        auto Mark = [&Read](int32 Line) { if (Line > 0 && Line < FirstMirrorLine) { Read[Line] = true; } };
        for (int32 c = 0; c < IndexColumns; ++c) { Mark(Defaults[c]); }
        for (const TPair<FString, TArray<int32>>& Pair : CellsOfKey)
        {
            for (const int32 Line : Pair.Value) { Mark(Line); }   // INDEX_NONE is not a line
        }
        return Read;
    }

    TArray<float> FSensorCells::BuildTexels(TFunctionRef<const FString*(int32 Row)> RowKey) const
    {
        TArray<float> Texels;
        Texels.SetNumZeroed(IndexColumns * TableRows);
        for (int32 Row = 0; Row < TableRows; ++Row)
        {
            const FString* Key = Row > 0 ? RowKey(Row) : nullptr;
            const TArray<int32>* Own = Key ? CellsOfKey.Find(*Key) : nullptr;
            for (int32 c = 0; c < IndexColumns; ++c)
            {
                const int32 Line = Own ? (*Own)[c] : INDEX_NONE;
                Texels[Row * IndexColumns + c] = static_cast<float>(Line != INDEX_NONE ? Line : Defaults[c]);
            }
        }
        return Texels;
    }
}
