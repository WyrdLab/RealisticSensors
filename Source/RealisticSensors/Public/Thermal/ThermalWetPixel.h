// ThermalWetPixel.h — a wet surface in material mode's picture, as pure functions (RS ADR-0066).
//
// SurfaceOf is what a value line says of a wet level. The rest is ThermalSide.ush's arithmetic again, term for term, for the
// automation tests, which no GPU serves: how much of the rain reaches a point, and the pixel between the dry surface and the wet
// one. A change here is a change there. Tests: RealisticSensors.Thermal.WetPixel.
#pragma once

#include "CoreMinimal.h"
#include "Thermal/ThermalBranchTable.h"
#include "Thermal/ThermalLevelRegistry.h"
#include "Thermal/ThermalWetness.h"

namespace RS::Thermal::Wet
{
    /** Rain falls straight down. A surface whose normal rises this far takes all of it, a level one or a roof; a wall takes none.
     *  NOTE: our own choice: rain on a wall needs the wind's way, and runs off. */
    inline constexpr float FacingFull = 0.35f;
    /** The roughness of a film. NOTE: our own choice, between a still puddle and what stands out of a thin film. */
    inline constexpr float WetRoughness = 0.25f;

    /**
     * A wet level as a value line has it.
     * @param Level  A level with a wet twin.
     * @return The surface.
     */
    inline Branch::FWetSurface SurfaceOf(const FThermalLevel& Level)
    {
        const FThermalWetTwin& Twin = Level.WetTwin.GetValue();
        Branch::FWetSurface Out;
        Out.Share             = Twin.WetShare;
        Out.LessDry_C         = Twin.T_C - Level.T_C;
        Out.AbsorptionSlope_C = Twin.AbsorptionSlope_C;
        Out.GainFactor        = Twin.Sun.Gain;
        Out.ColourGainFactor  = Twin.Sun.Colour;
        return Out;
    }

    /**
     * How much of the rain reaches a point: RsThermalRainReaching.
     * @param Scene       The scene line (Branch::PackRainCover).
     * @param WorldPos    The point, cm.
     * @param N           Where the surface faces, a unit vector.
     * @param bUnderWay   Its object moved since the map was drawn.
     * @param Stored      The map's depth at a texel of its square (x, y), cm.
     * @param TileTexels  The side of that square, texels.
     * @return 0 to 1.
     */
    inline float RainReaching(const Branch::FLine& Scene, const FVector3f& WorldPos, const FVector3f& N, bool bUnderWay,
                              TFunctionRef<float(int32, int32)> Stored, int32 TileTexels)
    {
        const float Facing = static_cast<float>(FMath::SmoothStep(0.0f, FacingFull, N.Z));
        const float* const M = &Scene.V[Branch::RainCoverTexel * 4];
        if (Facing <= 0.0f || bUnderWay || !(M[3] > 0.5f)) { return Facing; }
        const FVector3f Rel = WorldPos - FVector3f(M[0], M[1], M[2]);
        const FVector3f U(M[4], M[5], M[6]), V(M[8], M[9], M[10]), D(M[12], M[13], M[14]);
        const FVector2f At(FVector3f::DotProduct(Rel, U) + M[7], FVector3f::DotProduct(Rel, V) + M[11]);
        if (At.X < 0.0f || At.Y < 0.0f || At.X >= TileTexels || At.Y >= TileTexels) { return Facing; }
        const float Dist = FVector3f::DotProduct(Rel, D) + M[15];
        const float Rise = FMath::Max(N.Z, 0.01f);
        const FVector2f Slope(FVector3f::DotProduct(N, U) / FVector3f::DotProduct(U, U) / Rise,
                              FVector3f::DotProduct(N, V) / FVector3f::DotProduct(V, V) / Rise);
        float Open = 0.0f;
        for (int32 i = -1; i <= 1; ++i)
        {
            for (int32 j = -1; j <= 1; ++j)
            {
                const int32 X = FMath::Clamp(FMath::FloorToInt32(At.X) + i, 0, TileTexels - 1);
                const int32 Y = FMath::Clamp(FMath::FloorToInt32(At.Y) + j, 0, TileTexels - 1);
                const float Deeper = (X + 0.5f - At.X) * Slope.X + (Y + 0.5f - At.Y) * Slope.Y;
                Open += Stored(X, Y) >= Dist + FMath::Min(Deeper, 0.0f) ? 1.0f : 0.0f;
            }
        }
        return Facing * (Open / 9.0f);
    }

    /** What the thermal side has worked out for a pixel before the rain, and gives on after it. */
    struct FPixel
    {
        float T_C = 0.0f;
        float Eps = 1.0f;
        /** The material's own; below 0: never said. */
        float Roughness = -1.0f;
    };

    /** What of the dry pixel the wet one is made of again. */
    struct FPixelParts
    {
        /** The sun's part of the dry surface, and the same per unit of absorptivity, °C. */
        float SunPattern_C = 0.0f, PatternPerAlpha_C = 0.0f;
        /** The heat sources' and the micro variation's part, °C: a wet surface has it too. */
        float Added_C = 0.0f;
        /** How much more than its material's mean the pixel's own colour absorbs. */
        float MoreAbsorbed = 0.0f;
    };

    /**
     * A pixel of a surface that the rain reaches in part: RsThermalSide's wet branch, for a line that is neither fixed nor textured.
     * @param Line     The value line (Branch::PackWetSurface).
     * @param Dry      The pixel without rain.
     * @param Parts    What it was made of.
     * @param Reached  RainReaching.
     * @return The pixel; Dry itself where the line has no wet surface.
     */
    inline FPixel WetPixel(const Branch::FLine& Line, const FPixel& Dry, const FPixelParts& Parts, float Reached)
    {
        const float Mark = Line.V[Branch::LineWetFloat];
        if (!(Mark > 0.0f)) { return Dry; }
        const float* const Wet = &Line.V[Branch::WetTexel * 4 + 1];
        const float BaseT_C = Line.V[4];
        const float Wet_C = Parts.SunPattern_C * Wet[1] + (BaseT_C + Wet[0]) + Parts.Added_C
                          + Parts.MoreAbsorbed * (Wet[2] + Parts.PatternPerAlpha_C * Line.V[Branch::LineWetColourFloat]);
        const float Film = (Mark - 1.0f) * Reached;
        FPixel Out = Dry;
        Out.T_C = FMath::Lerp(Dry.T_C, Wet_C, Reached);
        Out.Eps = FMath::Lerp(Dry.Eps, WaterEmissivity, Film);
        if (Film > 0.0f)
        {
            const float Own = Dry.Roughness < 0.0f ? 1.0f : Dry.Roughness;
            Out.Roughness = FMath::Min(Own, FMath::Lerp(Own, WetRoughness, Film));
        }
        return Out;
    }
}
