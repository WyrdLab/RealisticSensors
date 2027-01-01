// ThermalShineTests.cpp — a smooth surface mirrors the sky and the ground (RS ADR-0060).
//
//   .SkyByDirection — the sky by direction is the sky by tilt taken apart: its cosine-weighted mean over the hemisphere is
//     the tilt table's face-up entry; it is coldest overhead and never below the horizon's.
//   .SurfaceLaw — ThermalSide.ush's RsThermalShine as a C++ copy reading the packed scene line: water at 80 degrees from
//     overhead reflects 0.39; a rough surface, and a strength of 0, mirror nothing; a matt view from straight above keeps
//     its emissivity; the mirrored radiance runs through the horizon without a step; no place leaves 0..1; mixing places
//     is mixing radiances. A rough floor shows the sky's mean over its lobe, as a fine sum over the law of its facets has it.
//   .ShaderNumbers — the positions, sizes and widths the shader names again are the C++ ones, and every term of its formula,
//     the call of it included, reads as the C++ copy does.
//   .SurroundingsAreTheCaptures — the environment changes between two captures: each picture's pixel, drawn with its own
//     capture's scene line, closes with its own capture's copy against a balance worked out in double precision; with the
//     other capture's copy it is degrees off. The outputs of a mirroring pixel beside a matt one. Values kept from the last
//     capture are worked out again when any one of the things they come from changes.
//   .NothingIsGuessed — no resolved sky, stencil mode, a strength that is not finite and the id pass: nothing mirrors, and
//     the scene line is the one of strength 0, float for float.
//   .OwnRoughnessWire — WireOwnRoughnessToSide wires the very output the switch takes into the thermal side, once; while
//     the strength is above 0 the walk counts the materials without that wire in one Warning, once, and still draws them.
//     The strength is 1 by default, and sensor_config.json carries it always.
// What the shader itself draws needs a GPU, and no test here has one: RealisticSensors.Thermal.MirrorRays.Sky holds its picture to the
// mean of many rays.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.Shine; Quit"

#include "Misc/AutomationTest.h"
#include "../TestSwitchedMaterial.h"
#include "../TestThermalFrames.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/Thermal/ThermalFrameCompute.h"
#include "Components/StaticMeshComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/SensorMetadata.h"
#include "Engine/StaticMesh.h"
#include "Interfaces/IPluginManager.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Misc/FileHelper.h"
#include "Thermal/ThermalBranchPins.h"
#include "Thermal/ThermalBranchTable.h"
#include "Thermal/ThermalSky.h"

#include <cmath>
#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace RsShineTest
{
    using namespace RS::Thermal;
    using namespace RS::Thermal::Branch;

    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr float HorizonHalfWidthDeg = 2.0f;
    constexpr int32 SkyWays = 32;
    constexpr float PerfectAlpha = 0.0001f;

    /** One texel table of the scene line at a fractional position (RsThermalSceneTable). */
    float Table(const FLine& L, const int32 First, const float Pos, const int32 Entries)
    {
        const int32 Lo = FMath::Clamp(FMath::FloorToInt(Pos), 0, Entries - 2);
        return FMath::Lerp(L.V[First * 4 + Lo], L.V[First * 4 + Lo + 1], FMath::Clamp(Pos - Lo, 0.0f, 1.0f));
    }

    /** The place of sky or ground one way (RsThermalSkyPlace). */
    float SkyPlace(const FLine& L, const FVector3f& M, const float Openness)
    {
        const float ElevationDeg = FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(M.Z, -1.0f, 1.0f)));
        const float Above = FMath::SmoothStep(-HorizonHalfWidthDeg, HorizonHalfWidthDeg, ElevationDeg);
        const float Sky = Table(L, ShineDirectionTexel, FMath::Max(ElevationDeg, 0.0f) / SkyDirectionStepDeg, SkyDirectionEntries);
        return FMath::Lerp(L.V[ShineTexel * 4], Sky, Above * FMath::Clamp(Openness, 0.0f, 1.0f));
    }

    /** The mean of it over the lobe of a mirror of this roughness (RsThermalLobe, RsThermalWayOf, RsThermalMirroredSky), with the
     *  engine's GetTangentBasis and ImportanceSampleVisibleGGX. */
    float MirroredSky(const FLine& L, const FVector3f& N, const FVector3f& V, const float R, const float Openness)
    {
        const float Alpha = FMath::Max(R * R, PerfectAlpha);
        const auto Look = [&](const FVector3f& Half)
        {
            const FVector3f Way = 2.0f * (V | Half) * Half - V;
            const float Into = Way | N;
            return SkyPlace(L, Into < 0.005f ? (Way + N * (0.005f - Into)).GetSafeNormal() : Way, Openness);
        };
        if (Alpha <= PerfectAlpha) { return Look(N); }
        const float Sign = N.Z >= 0.0f ? 1.0f : -1.0f, A = -1.0f / (Sign + N.Z), B = N.X * N.Y * A;
        const FVector3f X(1.0f + Sign * A * N.X * N.X, Sign * B, -Sign * N.X), Y(B, Sign + A * N.Y * N.Y, -N.Y);
        const FVector3f VT(V | X, V | Y, FMath::Max(V | N, 0.001f));
        const FVector3f Stretched = FVector3f(Alpha * VT.X, Alpha * VT.Y, VT.Z).GetSafeNormal();
        const float S2 = FMath::Square(1.0f + FMath::Sqrt(VT.X * VT.X + VT.Y * VT.Y)), A2 = Alpha * Alpha;
        const float Bound = (S2 - A2 * S2) / (S2 + A2 * VT.Z * VT.Z);
        float Place = 0.0f;
        for (int32 k = 0; k < SkyWays; ++k)
        {
            const float Phi = 2.0f * UE_PI * FMath::Frac(0.5f + k * 0.6180339887f);
            const float Z = FMath::Lerp(1.0f, -Bound * Stretched.Z, (k + 0.5f) / SkyWays);
            const float SinTheta = FMath::Sqrt(FMath::Clamp(1.0f - Z * Z, 0.0f, 1.0f));
            const FVector3f H = FVector3f(SinTheta * FMath::Cos(Phi), SinTheta * FMath::Sin(Phi), Z) + Stretched;
            const FVector3f Facet = FVector3f(Alpha * H.X, Alpha * H.Y, FMath::Max(H.Z, 0.0f)).GetSafeNormal();
            Place += Look(Facet.X * X + Facet.Y * Y + Facet.Z * N) / SkyWays;
        }
        return Place;
    }

    struct FShinePixel
    {
        float Eps = 0.0f, Place = 0.0f;
        bool bMirrors = false;
    };

    /** RsThermalShine, term for term, on a packed scene line. V points toward the camera. */
    FShinePixel Shine(const FLine& L, const float Roughness, const float Eps, const float FSky, const float Openness,
                      const FVector3f& N, const FVector3f& V)
    {
        const float R = FMath::Clamp(Roughness, 0.0f, 1.0f);
        const float Gloss = L.V[1 * 4 + 2] * (1.0f - R) * (1.0f - R);
        const float Grazing = 1.0f - FMath::Clamp(FMath::Abs(FVector3f::DotProduct(N, V)), 0.0f, 1.0f);
        const float S = Grazing * Grazing * Grazing * Grazing * Grazing;
        const float Rho0 = 1.0f - Eps;
        const float Rho = Rho0 + Gloss * (1.0f - Rho0) * S;
        const float Mirrored = FMath::Clamp(Gloss * (Rho0 + (1.0f - Rho0) * S) / FMath::Max(Rho, 0.000001f), 0.0f, 1.0f);
        const float Ground = L.V[ShineTexel * 4];
        const float TiltDeg = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(2.0f * FSky - 1.0f, -1.0f, 1.0f)));
        const float Diffuse = FMath::Lerp(Ground, Table(L, ShineTiltTexel, TiltDeg / TiltTableStepDeg, TiltTableEntries), FSky);
        const float Mirror = MirroredSky(L, N, V, R, Openness);
        return { 1.0f - Rho, FMath::Lerp(Diffuse, Mirror, Mirrored), Gloss > 0.0f };
    }

    /** The unit vector toward a camera this far from overhead, to the north. */
    FVector3f Toward(const float FromOverheadDeg)
    {
        const float A = FMath::DegreesToRadians(FromOverheadDeg);
        return FVector3f(FMath::Sin(A), 0.0f, FMath::Cos(A));
    }

    /** A frame's copy with a resolved clear sky, made by hand. */
    FThermalFrameSettings Copy(const float Air_C = 27.0f, const float Ground_C = 48.0f)
    {
        FThermalFrameSettings F;
        F.SourceMode = EThermalSourceMode::Material;
        F.Env.AirTemperature_C = Air_C;
        F.Env.SkyInbandTotalEmissivityLBL = 0.80f;
        F.Env.SkyInbandClearEmissivity = 0.55f;
        F.Env.CloudFractionEffective = 0.0f;
        F.Env.SkyOpenness = 1.0f;
        F.Env.SkyInbandEmissivity = 0.55f;
        F.Env.SkyTemperatureInband_C = SkyTemperatureInbandFromEmissivity(0.55f, Air_C);
        F.GroundTemperature_C = Ground_C;
        return F;
    }

    FLine SceneLineOf(const FShineValues& Values, const float EmitMaterialId = 0.0f)
    {
        FSceneValues Scene;
        Scene.Shine = Values;
        Scene.EmitMaterialId = EmitMaterialId;
        return PackSceneLine(Scene);
    }

    /** The same mean for a surface that faces N, seen from V, by the law of its facets and not by ways drawn from them: a fine
     *  sum over all facets that send the view off the surface, each for as much of it as is seen.
     *  Ref: Walter et al. 2007, "Microfacet models for refraction through rough surfaces" (GGX). */
    double LobeMean(const FLine& L, const FVector3f& Facing, const FVector3f& SeenFrom, const double R)
    {
        constexpr int32 Leans = 2000, Turns = 720;
        const double A2 = FMath::Pow(R, 4.0);
        const FVector3d N(Facing), V(SeenFrom);
        FVector3d X, Y;
        N.FindBestAxisVectors(X, Y);
        double Sum = 0.0, Weight = 0.0;
        for (int32 i = 0; i < Leans; ++i)
        {
            // Even steps of the share of all facets that lean less: tan^2 = a^2 u / (1 - u), each as much of the floor as any other.
            const double U = (i + 0.5) / Leans, Tan2 = A2 * U / (1.0 - U), Cos = 1.0 / std::sqrt(1.0 + Tan2), Sin = std::sqrt(1.0 - Cos * Cos);
            for (int32 j = 0; j < Turns; ++j)
            {
                const double Turn = 2.0 * UE_DOUBLE_PI * (j + 0.5) / Turns;
                const FVector3d H = Sin * std::cos(Turn) * X + Sin * std::sin(Turn) * Y + Cos * N;
                const double Seen = V | H;
                const FVector3d Way = 2.0 * Seen * H - V;
                if (Seen <= 0.0 || (Way | N) <= 0.0) { continue; }
                // D cos dH is the same for each; what is seen of a facet is V.H / cos.
                Sum += Seen / Cos * SkyPlace(L, FVector3f(Way), 1.0f);
                Weight += Seen / Cos;
            }
        }
        return Sum / Weight;
    }

    double Kelvin4(const double T_C) { return std::pow(T_C + 273.15, 4.0); }

    /** What a level, perfectly smooth surface's pixel reads, worked out in double precision straight from a frame's copy (the
     *  R-grey rung, strength 1, an open sky): no table, no place, no packed line. */
    double LevelSurface_C(const FThermalFrameSettings& F, const double Eps, const double T_C, const double FromOverheadDeg)
    {
        const double CosZenith = std::cos(FMath::DegreesToRadians(FromOverheadDeg));
        const double S = std::pow(1.0 - CosZenith, 5.0);
        const double Rho = (1.0 - Eps) + Eps * S;
        const float Shape = SkyAngularEmissivity(F.Env.SkyInbandTotalEmissivityLBL, static_cast<float>(CosZenith))
            / TiltSkyPartShape(F.Env.SkyInbandTotalEmissivityLBL, 0.0f);
        const float Window = ApplyCloudCoverInband(FMath::Min(F.Env.SkyInbandClearEmissivity * Shape, 1.0f),
            F.Env.CloudFractionEffective, F.Env.AirTemperature_C);
        const double Sky = Kelvin4(SkyTemperatureInbandFromEmissivity(Window, F.Env.AirTemperature_C));
        return std::pow((1.0 - Rho) * Kelvin4(T_C) + Rho * Sky, 0.25) - 273.15;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShineSkyByDirectionTest,
    "RealisticSensors.Thermal.Shine.SkyByDirection", RsShineTest::TestFlags)
bool FRSThermalShineSkyByDirectionTest::RunTest(const FString& Parameters)
{
    using namespace RsShineTest;
    for (const float Cloud : { 0.0f, 0.4f })
    {
        const FSkyTiltTable Tilt = BuildSkyTiltTable(0.80f, 0.55f, Cloud, 27.0f);
        const FSkyDirectionTable Direction = BuildSkyDirectionTable(0.80f, 0.55f, Cloud, 27.0f);
        // The mean over the hemisphere with the cosine from the zenith as its weight: the integral of 2 sin(e) cos(e) de.
        double Mean = 0.0;
        bool bFalls = true;
        for (int32 j = 0; j + 1 < SkyDirectionEntries; ++j)
        {
            const double A = FMath::DegreesToRadians(double(j) * SkyDirectionStepDeg);
            const double B = FMath::DegreesToRadians(double(j + 1) * SkyDirectionStepDeg);
            Mean += 0.5 * (Direction.WindowEmissivity[j] + Direction.WindowEmissivity[j + 1])
                * (std::pow(std::sin(B), 2.0) - std::pow(std::sin(A), 2.0));
            bFalls &= Direction.WindowEmissivity[j + 1] <= Direction.WindowEmissivity[j];
        }
        TestEqual(*FString::Printf(TEXT("cloud %.1f: the hemisphere's mean is the face-up sky"), Cloud),
                  static_cast<float>(Mean), Tilt.WindowEmissivity[0], 0.003f);
        TestTrue(TEXT("coldest overhead"), bFalls && Direction.WindowEmissivity[SkyDirectionEntries - 1] < Tilt.WindowEmissivity[0]);
        TestTrue(TEXT("at the horizon no colder than the air by much, never warmer"),
                 Direction.WindowEmissivity[0] > 0.9f && Direction.WindowEmissivity[0] <= 1.0f);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShineSurfaceLawTest,
    "RealisticSensors.Thermal.Shine.SurfaceLaw", RsShineTest::TestFlags)
bool FRSThermalShineSurfaceLawTest::RunTest(const FString& Parameters)
{
    using namespace RsShineTest;
    const FVector3f Up(0.0f, 0.0f, 1.0f);
    FThermalFrameSettings F = Copy();
    FShineValues Values;
    TestTrue(TEXT("precondition: the sky is resolved"), ResolveShine(F, 1.0f, Values));
    const FLine Line = SceneLineOf(Values);

    // Ref: water's refractive index near 10 um is about 1.2 (Hale & Querry 1973), its emissivity from above 0.985.
    const FShinePixel Water = Shine(Line, 0.0f, 0.985f, 1.0f, 1.0f, Up, Toward(80.0f));
    TestTrue(TEXT("water mirrors"), Water.bMirrors);
    TestEqual(TEXT("water seen 80 degrees from overhead reflects"), 1.0f - Water.Eps, 0.3945f, 0.001f);
    TestEqual(TEXT("and from overhead what it did"), Shine(Line, 0.0f, 0.985f, 1.0f, 1.0f, Up, Toward(0.0f)).Eps, 0.985f, 1.0e-6f);
    TestFalse(TEXT("a surface of roughness 1 mirrors nothing"), Shine(Line, 1.0f, 0.985f, 1.0f, 1.0f, Up, Toward(80.0f)).bMirrors);
    TestEqual(TEXT("half the strength, half the rise"), 1.0f - Shine(SceneLineOf([Values]() { FShineValues H = Values; H.Strength = 0.5f; return H; }()),
        0.0f, 0.985f, 1.0f, 1.0f, Up, Toward(80.0f)).Eps, 0.015f + 0.5f * (0.3945f - 0.015f), 0.001f);

    // A level mirror from overhead shows the zenith, the coldest there is: place 0.
    TestEqual(TEXT("a polished metal from overhead shows the zenith"), Shine(Line, 0.0f, 0.0f, 1.0f, 1.0f, Up, Up).Place, 0.0f, 1.0e-5f);
    TestEqual(TEXT("under a roof, the ground"), Shine(Line, 0.0f, 0.0f, 0.0f, 0.0f, Up, Up).Place, Values.Ground, 1.0e-5f);
    // Half and half of two surroundings is the mean of their radiances.
    const FShinePixel Half = Shine(Line, 0.0f, 0.0f, 0.0f, 0.5f, Up, Up);
    const double Radiance = F.ReflectedCold + double(Half.Place) * (double(F.ReflectedWarm) - F.ReflectedCold);
    const double Zenith = Kelvin4(SkyTemperatureInbandFromEmissivity(
        BuildSkyDirectionTable(0.80f, 0.55f, 0.0f, 27.0f).WindowEmissivity[SkyDirectionEntries - 1], 27.0f));
    TestEqual(TEXT("places mix as radiances"), Radiance / (0.5 * (Zenith + Kelvin4(48.0))), 1.0, 1.0e-4);

    // A rough floor at a flat angle looks mostly higher up than its mirrored way, and sees a colder sky there.
    for (const float FromOverheadDeg : { 60.0f, 80.0f, 86.0f })
    {
        // Level, and leaning 15 degrees to one side: only there does it matter which way round the surface's own axes are used.
        for (const float LeanDeg : { 0.0f, 15.0f })
        {
            const float Lean = FMath::DegreesToRadians(LeanDeg), From = FMath::DegreesToRadians(FromOverheadDeg);
            const FVector3f N(0.0f, FMath::Sin(Lean), FMath::Cos(Lean)), V = FMath::Sin(From) * FVector3f(1.0f, 0.0f, 0.0f) + FMath::Cos(From) * N;
            const float Law = static_cast<float>(LobeMean(Line, N, V, 0.25)), Ways = MirroredSky(Line, N, V, 0.25f, 1.0f);
            const FString What = FString::Printf(TEXT("a floor of roughness 0.25 that leans %.0f degrees, seen %.0f degrees from its normal: the mean over its lobe"),
                LeanDeg, FromOverheadDeg);
            AddInfo(FString::Printf(TEXT("%s is %.4f, by the ways %.4f, one way %.4f"), *What, Law, Ways, MirroredSky(Line, N, V, 0.0f, 1.0f)));
            TestEqual(*What, Ways, Law, 0.01f);
        }
    }

    // A standing mirror, the view tilting through the horizon: from the ground's radiance to the sky's without a step.
    for (const float Roughness : { 0.0f, 0.3f, 0.8f })
    {
        float Last = std::numeric_limits<float>::quiet_NaN(), Largest = 0.0f;
        bool bInside = true;
        for (float Deg = -40.0f; Deg <= 40.0f; Deg += 0.1f)
        {
            const float A = FMath::DegreesToRadians(Deg);
            const FShinePixel P = Shine(Line, Roughness, 0.05f, 0.5f, 1.0f, FVector3f(1.0f, 0.0f, 0.0f),
                                        FVector3f(FMath::Cos(A), 0.0f, -FMath::Sin(A)));   // the mirrored way rises by Deg
            if (!FMath::IsNaN(Last)) { Largest = FMath::Max(Largest, FMath::Abs(P.Place - Last)); }
            bInside &= P.Place >= 0.0f && P.Place <= 1.0f;
            Last = P.Place;
        }
        TestTrue(*FString::Printf(TEXT("roughness %.1f: no step at the horizon (largest over 0.1 degree %.4f)"), Roughness, Largest), Largest < 0.02f);
        TestTrue(TEXT("every place in 0..1"), bInside);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShineShaderNumbersTest,
    "RealisticSensors.Thermal.Shine.ShaderNumbers", RsShineTest::TestFlags)
bool FRSThermalShineShaderNumbersTest::RunTest(const FString& Parameters)
{
    using namespace RsShineTest;
    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("RealisticSensors"));
    FString Shader;
    if (!TestTrue(TEXT("ThermalSide.ush was read"), Plugin.IsValid()
            && FFileHelper::LoadFileToString(Shader, *(Plugin->GetBaseDir() / TEXT("Shaders/Private/ThermalSide.ush")))))
    {
        return false;
    }
    TArray<FString> Wants = {
        FString::Printf(TEXT("const int ShineTexel = %d;"), ShineTexel),
        FString::Printf(TEXT("const int ShineTiltTexel = %d;"), ShineTiltTexel),
        FString::Printf(TEXT("const int ShineDirectionTexel = %d;"), ShineDirectionTexel),
        FString::Printf(TEXT("const int TiltEntries = %d;"), TiltTableEntries),
        FString::Printf(TEXT("const int DirectionEntries = %d;"), SkyDirectionEntries),
        FString::Printf(TEXT("const float TiltStepDeg = %.1f;"), TiltTableStepDeg),
        FString::Printf(TEXT("const float DirectionStepDeg = %.1f;"), SkyDirectionStepDeg),
        FString::Printf(TEXT("const float HorizonHalfWidthDeg = %.1f;"), HorizonHalfWidthDeg),
        FString::Printf(TEXT("const int SkyWays = %d;"), SkyWays),
        FString::Printf(TEXT("static const float PerfectAlpha = %.4f;"), PerfectAlpha),
        // The terms of the copy above, as the shader writes them.
        TEXT("float RsThermalGloss(float Strength, float R) { return Strength * (1.0 - R) * (1.0 - R); }"),
        TEXT("float Gloss = RsThermalGloss(Strength, R);"),
        TEXT("float R = saturate(Roughness);"),
        TEXT("float Grazing = 1.0 - saturate(abs(dot(N, V)));"),
        TEXT("float Rho0 = 1.0 - Eps;"),
        TEXT("float4 Around = ValuesTex.Load(int3(ShineTexel, 0, 0));"),
        TEXT("float Ground = Around.x;"),
        TEXT("float TiltDeg = degrees(acos(clamp(2.0 * FSky - 1.0, -1.0, 1.0)));"),
        TEXT("return lerp(Ground, RsThermalSceneTable(ValuesTex, ShineTiltTexel, TiltDeg / TiltStepDeg, TiltEntries), FSky);"),
        TEXT("float Diffuse = RsThermalDiffusePlace(ValuesTex, Ground, FSky);"),
        TEXT("float ElevationDeg = degrees(asin(clamp(M.z, -1.0, 1.0)));"),
        TEXT("float Above = smoothstep(-HorizonHalfWidthDeg, HorizonHalfWidthDeg, ElevationDeg);"),
        TEXT("float Sky = RsThermalSceneTable(ValuesTex, ShineDirectionTexel, max(ElevationDeg, 0.0) / DirectionStepDeg, DirectionEntries);"),
        TEXT("int Lo = clamp((int)floor(Pos), 0, Entries - 2);"),
        TEXT("int Hi = Lo + 1;"),
        TEXT("float4 A = ValuesTex.Load(int3(First + (Lo >> 2), 0, 0));"),
        TEXT("float4 B = ValuesTex.Load(int3(First + (Hi >> 2), 0, 0));"),
        TEXT("return lerp(A[Lo & 3], B[Hi & 3], saturate(Pos - (float)Lo));"),
        TEXT("float Eps = saturate(V0.x), Roughness = OwnRoughness;"),   // before the rain (RS ADR-0066)
        TEXT("Surface.FSky = saturate(FSky);"),
        TEXT("Surface.Openness = V1.z;"),
        TEXT("Surface.ShineStrength = S1.z;"),
        TEXT("RsThermalShine(ValuesTex, Surface.ShineStrength, Surface.Roughness, Surface.Eps, Surface.FSky, Surface.Openness,"),
        TEXT("return Grazing * Grazing * Grazing * Grazing * Grazing;"),
        TEXT("float S = RsThermalGrazingRise(N, V);"),
        TEXT("float Rho = Rho0 + Gloss * (1.0 - Rho0) * S;"),
        TEXT("float Mirrored = saturate(Gloss * (Rho0 + (1.0 - Rho0) * S) / max(Rho, 0.000001));"),
        TEXT("float RsThermalMirrorAlpha(float R) { return max(R * R, PerfectAlpha); }"),
        TEXT("Lobe.Basis = GetTangentBasis(N);"),
        TEXT("const float3 VT = mul(Lobe.Basis, V);"),
        TEXT("Lobe.VT = float3(VT.xy, max(VT.z, 0.001));"),
        TEXT("Lobe.Alpha > PerfectAlpha ? ImportanceSampleVisibleGGX(E, Lobe.Alpha, Lobe.VT).xyz : float3(0.0, 0.0, 1.0);"),
        TEXT("const float3 Half = mul(Facet, Lobe.Basis);"),
        TEXT("const float3 L = 2.0 * dot(Lobe.V, Half) * Half - Lobe.V;"),
        TEXT("return Into < 0.005 ? normalize(L + Lobe.NFlat * (0.005 - Into)) : L;"),
        TEXT("[branch] if (Lobe.Alpha <= PerfectAlpha) { return RsThermalSkyPlace(ValuesTex, Ground, RsThermalWayOf(Lobe, 0.0), Openness); }"),
        TEXT("const float2 E = float2(frac(0.5 + k * 0.6180339887), (k + 0.5) / float(SkyWays));"),
        TEXT("Place += RsThermalSkyPlace(ValuesTex, Ground, RsThermalWayOf(Lobe, E), Openness) / float(SkyWays);"),
        TEXT("return lerp(Ground, Sky, Above * saturate(Openness));"),
        TEXT("float Mirror = RsThermalMirroredSky(ValuesTex, Ground, RsThermalLobe(N, N, V, R), Openness);"),
        TEXT("[branch] if (!(Gloss > 0.0)) { return float4(1.0 - Rho, Diffuse, 0.0, Around.w); }"),
        TEXT("return float4(1.0 - Rho, lerp(Diffuse, Mirror, Mirrored), 1.0, Around.w);"),
        TEXT("RsThermalEncodeMirrorPixel(Shine.x, Surface.T_C, Shine.y, Shine.w);"),
    };
    for (const FString& Want : Wants)
    {
        TestTrue(*FString::Printf(TEXT("the shader says '%s'"), *Want), Shader.Contains(Want, ESearchCase::CaseSensitive));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShineSurroundingsTest,
    "RealisticSensors.Thermal.Shine.SurroundingsAreTheCaptures", RsShineTest::TestFlags)
bool FRSThermalShineSurroundingsTest::RunTest(const FString& Parameters)
{
    using namespace RsShineTest;
    using namespace RealisticSensorsTests;
    FControllerFixture Fx;
    UThermalWorldSubsystem* const Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* const Climate = NewObject<UThermalClimateProfile>(Fx.World);
    Climate->AirTemperatureMean_C = 27.0f;
    Climate->AirTemperatureRange_C = 0.0f;
    Climate->CloudCover_frac = 0.0f;
    Subsys->DefaultClimateProfile = Climate;

    UTestQueuedThermalSensor* const Sensor = NewObject<UTestQueuedThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Sensor->Config.ShineStrength = 1.0f;
    Sensor->Config.bExportAllDebugChannels = true;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    const auto Timing = [](const int64 Frame) { FSensorTimingInfo T; T.FrameNumber = Frame; return T; };

    // Two captures, the climate changed between them; the first one's pixels come back after the second.
    const FThermalFrameSettings First = Sensor->MakeOwnCopy(Timing(1));
    const FShineValues FirstValues = Sensor->BranchShine;
    Climate->AirTemperatureMean_C = -5.0f;
    const FThermalFrameSettings Second = Sensor->MakeOwnCopy(Timing(2));
    const FShineValues SecondValues = Sensor->BranchShine;
    if (!TestTrue(TEXT("precondition: the air changed, and both mirror"),
        First.Env.AirTemperature_C - Second.Env.AirTemperature_C > 20.0f && First.ShineStrength == 1.0f && Second.ShineStrength == 1.0f))
    {
        return false;
    }

    // The sensor keeps its values while nothing they come from has changed: kept or not, they are the ones a first capture
    // would work out.
    FThermalFrameSettings Copy = Second;
    FShineValues Fresh, Kept = SecondValues;
    TestTrue(TEXT("worked out afresh"), ResolveShine(Copy, 1.0f, Fresh));
    TestTrue(TEXT("kept"), ResolveShine(Copy, 1.0f, Kept));
    TestTrue(TEXT("after the change of climate: the values of a first capture"), FMemory::Memcmp(&Fresh, &SecondValues, sizeof(Fresh)) == 0);
    TestTrue(TEXT("kept values are the same"), FMemory::Memcmp(&Fresh, &Kept, sizeof(Fresh)) == 0);
    struct FChange { const TCHAR* What; void (*Change)(FThermalFrameSettings&); };
    const FChange Changes[] = {
        { TEXT("the sky's total emissivity"), [](FThermalFrameSettings& F) { F.Env.SkyInbandTotalEmissivityLBL += 0.05f; } },
        { TEXT("its clear window's"), [](FThermalFrameSettings& F) { F.Env.SkyInbandClearEmissivity += 0.05f; } },
        { TEXT("the cloud"), [](FThermalFrameSettings& F) { F.Env.CloudFractionEffective = 0.5f; } },
        { TEXT("the air"), [](FThermalFrameSettings& F) { F.Env.AirTemperature_C += 1.0f; } },
        { TEXT("the ground"), [](FThermalFrameSettings& F) { F.GroundTemperature_C += 30.0f; } },
        { TEXT("the spectral mode"), [](FThermalFrameSettings& F) { F.SpectralMode = EThermalSpectralMode::RBand; } },
        { TEXT("the band's low end"), [](FThermalFrameSettings& F) { F.BandLowMicrons += 1.0f; } },
        { TEXT("the band's high end"), [](FThermalFrameSettings& F) { F.BandHighMicrons -= 1.0f; } },
    };
    Copy.SpectralMode = EThermalSpectralMode::RBand;   // the two ends of the band count in it alone
    for (const auto& [What, Change] : Changes)
    {
        FThermalFrameSettings Before = Copy;
        if (What == Changes[5].What) { Before.SpectralMode = EThermalSpectralMode::RGrey; }
        FThermalFrameSettings After = Before;
        Change(After);
        FShineValues Old, New;
        ResolveShine(Before, 1.0f, Old);
        FShineValues Used = Old;
        ResolveShine(After, 1.0f, Used);
        ResolveShine(After, 1.0f, New);
        TestTrue(*FString::Printf(TEXT("%s changed: worked out again"), What), FMemory::Memcmp(&New, &Used, sizeof(New)) == 0
            && (New.ReflectedCold != Old.ReflectedCold || New.ReflectedWarm != Old.ReflectedWarm
                || FMemory::Memcmp(New.SkyByDirection, Old.SkyByDirection, sizeof(New.SkyByDirection)) != 0));
    }

    // One mirroring pixel, a matt one, and the sky, in each picture.
    constexpr float Eps = 0.85f, T_C = 12.0f, FromOverheadDeg = 70.0f;
    const auto Picture = [&](const FThermalFrameSettings& Own, const FShineValues& Values)
    {
        const FShinePixel Mirroring = Shine(SceneLineOf(Values), 0.0f, Eps, 1.0f, 1.0f, FVector3f(0.0f, 0.0f, 1.0f), Toward(FromOverheadDeg));
        FFrameInput In;
        In.Timing = Timing(1);
        In.Settings = Own;
        In.Pixels = MakeHdr16ReadbackFrame({ ThermalMirrorPixel(T_C, Mirroring.Eps, Mirroring.Place), ThermalSurfacePixel(T_C, 0.6f, 1.0f),
            FLinearColor(0.0f, 0.0f, 0.0f, 1.0f) }, 3, 1);
        In.Memory = MakeShared<FFrameMemory, ESPMode::ThreadSafe>();
        TMap<FString, TArray<float>> Fields;
        for (const FSensorFrameRecord& R : ComputeFrame(MoveTemp(In)).Records)
        {
            if (R.Payload->GetKind() != ESensorRecordKind::HdrImage) { continue; }
            for (const FLinearColor& Px : R.Payload->GetHdr()) { Fields.FindOrAdd(R.Channel).Add(Px.R); }
        }
        return Fields;
    };
    for (const auto& [Own, Values, Name] : { MakeTuple(&First, &FirstValues, TEXT("first")), MakeTuple(&Second, &SecondValues, TEXT("second")) })
    {
        TMap<FString, TArray<float>> P = Picture(*Own, *Values);
        const TArray<float>& Surface = P.FindOrAdd(TEXT("debug_surface_temp"));
        const TArray<float>& Shift = P.FindOrAdd(TEXT("debug_apparent_minus_surface"));
        const TArray<float>& Emissivity = P.FindOrAdd(TEXT("debug_emissivity"));
        const TArray<float>& SkyView = P.FindOrAdd(TEXT("debug_sky_view_factor"));
        const TArray<float>& Reflected = P.FindOrAdd(TEXT("debug_reflected_env_temp"));
        if (!TestTrue(TEXT("the picture's channels"), Surface.Num() == 3 && Shift.Num() == 3 && Emissivity.Num() == 3
            && SkyView.Num() == 3 && Reflected.Num() == 3)) { return false; }
        TestEqual(*FString::Printf(TEXT("the %s capture's mirroring pixel, against its own surroundings worked out apart"), Name),
            Surface[0] + Shift[0], static_cast<float>(LevelSurface_C(*Own, Eps, T_C, FromOverheadDeg)), 0.1f);
        TestTrue(TEXT("its emissivity is the one in force"), Emissivity[0] < Eps - 0.05f);
        TestTrue(TEXT("it has no sky view"), FMath::IsNaN(SkyView[0]) && SkyView[1] == 1.0f);
        for (int32 i = 0; i < 2; ++i)
        {
            const double L = Emissivity[i] * Kelvin4(Surface[i]) + (1.0 - Emissivity[i]) * Kelvin4(Reflected[i]);
            TestEqual(*FString::Printf(TEXT("pixel %d closes with the reflected temperature"), i),
                static_cast<float>(std::pow(L, 0.25) - 273.15), Surface[i] + Shift[i], 0.01f);
        }
        TestTrue(TEXT("the sky reflects nothing"), FMath::IsNaN(Reflected[2]));
    }
    const float Mixed = Picture(Second, FirstValues)[TEXT("debug_apparent_minus_surface")][0]
        - Picture(First, FirstValues)[TEXT("debug_apparent_minus_surface")][0];
    TestTrue(*FString::Printf(TEXT("read with the other capture's copy it is far off (%.2f C)"), Mixed), FMath::Abs(Mixed) > 1.0f);

    // The new channel is in the dump only while surfaces mirror, and in an output of its own always.
    Sensor->Config.ShineStrength = 0.0f;
    const FThermalFrameSettings Off = Sensor->MakeOwnCopy(Timing(3));
    TestEqual(TEXT("strength 0: none in force"), Off.ShineStrength, 0.0f);
    TestFalse(TEXT("strength 0: the dump is as before"), Picture(Off, Sensor->BranchShine).Contains(TEXT("debug_reflected_env_temp")));
    FThermalFrameSettings Asked = Off;
    Asked.Outputs = { FThermalOutputConfig(true, TEXT("mirrored"), EThermalOutputType::TemperatureRawEXR) };
    Asked.Outputs[0].DebugChannel = EThermalDebugChannel::ReflectedTemperature;
    const TMap<FString, TArray<float>> OfItsOwn = Picture(Asked, Sensor->BranchShine);
    TestTrue(TEXT("strength 0: an output of its own is written"), OfItsOwn.Contains(TEXT("mirrored")) && FMath::IsFinite(OfItsOwn[TEXT("mirrored")][1]));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShineNothingIsGuessedTest,
    "RealisticSensors.Thermal.Shine.NothingIsGuessed", RsShineTest::TestFlags)
bool FRSThermalShineNothingIsGuessedTest::RunTest(const FString& Parameters)
{
    using namespace RsShineTest;
    const FLine Plain = SceneLineOf(FShineValues());
    const auto SameLine = [&Plain](const FLine& L) { return FMemory::Memcmp(L.V, Plain.V, sizeof(L.V)) == 0; };
    FShineValues Values;

    FThermalFrameSettings NoSky;
    NoSky.SourceMode = EThermalSourceMode::Material;
    NoSky.Env = FThermalEnvironment();
    NoSky.Env.SkyInbandTotalEmissivityLBL = NoSky.Env.SkyInbandClearEmissivity = 0.0f;
    TestFalse(TEXT("no resolved sky: refused"), ResolveShine(NoSky, 1.0f, Values));
    TestTrue(TEXT("and nothing mirrors"), NoSky.ShineStrength == 0.0f && SameLine(SceneLineOf(Values)));

    for (const float Strength : { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN() })
    {
        FThermalFrameSettings F = Copy();
        TestTrue(TEXT("no strength is no fault"), ResolveShine(F, Strength, Values));
        TestTrue(TEXT("and nothing mirrors"), F.ShineStrength == 0.0f && F.ReflectedWarm == 0.0f && SameLine(SceneLineOf(Values)));
    }
    FThermalFrameSettings F = Copy();
    ResolveShine(F, 3.0f, Values);
    TestEqual(TEXT("a strength above 1 is 1"), F.ShineStrength, 1.0f);
    FSceneValues Id;
    Id.EmitMaterialId = 1.0f;
    const FLine PlainId = PackSceneLine(Id), WithShine = SceneLineOf(Values, 1.0f);
    TestTrue(TEXT("the id pass's scene line is as before"), FMemory::Memcmp(PlainId.V, WithShine.V, sizeof(PlainId.V)) == 0);

    // One temperature all round: no span to divide by.
    FThermalFrameSettings Room = Copy(20.0f, 20.0f);
    Room.Env.SkyInbandTotalEmissivityLBL = Room.Env.SkyInbandClearEmissivity = 1.0f;
    TestTrue(TEXT("a room at one temperature resolves"), ResolveShine(Room, 1.0f, Values));
    const FShinePixel P = Shine(SceneLineOf(Values), 0.0f, 0.5f, 1.0f, 1.0f, FVector3f(0.0f, 0.0f, 1.0f), Toward(60.0f));
    TestEqual(TEXT("and reflects that temperature"), std::pow(double(FMath::Lerp(Room.ReflectedCold, Room.ReflectedWarm, P.Place)), 0.25) - 273.15, 20.0, 0.01);
    return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalShineOwnRoughnessWireTest,
    "RealisticSensors.Thermal.Shine.OwnRoughnessWire", RsShineTest::TestFlags)
bool FRSThermalShineOwnRoughnessWireTest::RunTest(const FString& Parameters)
{
    using RealisticSensorsTests::MakeSwitchedMaterial;
    // A material as an earlier version of the scene tool left it: both calls, the switch taking the material's roughness,
    // the thermal side not.
    UMaterial* const Mat = MakeSwitchedMaterial(TEXT("RsShineTestOwnRoughness"));
    UMaterialExpressionConstant* const Smooth = NewObject<UMaterialExpressionConstant>(Mat);
    Smooth->R = 0.1f;
    Mat->GetExpressionCollection().AddExpression(Smooth);
    UMaterialExpressionMaterialFunctionCall* const Side = NewObject<UMaterialExpressionMaterialFunctionCall>(Mat);
    Mat->GetExpressionCollection().AddExpression(Side);
    Side->SetMaterialFunction(LoadObject<UMaterialFunction>(nullptr,
        TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_ThermalSide.MF_ThermalSide")));
    bool bWired = true;
    AddInfo(URsThermalBranchPinLibrary::WireOwnRoughnessToSide(Mat, bWired));
    TestFalse(TEXT("nothing to wire while the switch takes no roughness"), bWired);
    for (UMaterialExpression* E : Mat->GetExpressions())
    {
        if (!RS::Thermal::Branch::IsSwitchCall(E)) { continue; }
        UMaterialExpressionMaterialFunctionCall* const Switch = CastChecked<UMaterialExpressionMaterialFunctionCall>(E);
        for (int32 i = 0; i < Switch->FunctionInputs.Num(); ++i)
        {
            if (Switch->GetInputNameWithType(i, false) == FName(TEXT("OwnRoughness"))) { Switch->GetInput(i)->Connect(0, Smooth); }
        }
    }

    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* const Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Sensor->Config.AbsorptionDetailStrength = 0.0f;   // it says the same of the colour
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    AActor* const Owner = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* const Mesh = NewObject<UStaticMeshComponent>(Owner);
    Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    Mesh->SetMaterial(0, Mat);
    Owner->AddInstanceComponent(Mesh);
    Mesh->RegisterComponent();

    const auto ConfigText = [Sensor]()
    {
        FSensorMetadataBuilder Builder;
        static_cast<const UCameraSensorBase*>(Sensor)->PopulateConfigMetadata(Builder);
        return Builder.ToJSON();
    };
    const FString Said = TEXT("ownroughness:") + Mat->GetPathName();
    const auto IsLeftOut = [Sensor, Mesh]()
    {
        return Sensor->BranchLeftOut.ContainsByPredicate(
            [Mesh](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == Mesh; });
    };
    AddExpectedMessagePlain(TEXT("the shine is on, and 1 material(s) were prepared before their thermal side took their own roughness"),
                            ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TestEqual(TEXT("on by default"), Sensor->Config.ShineStrength, 1.0f);
    Sensor->Config.ShineStrength = 0.0f;
    TestTrue(TEXT("sensor_config.json says that it is off"), ConfigText().Contains(TEXT("\"shine_strength\": 0")));
    Sensor->ResolveBranchRows(*Fx.World);
    TestFalse(TEXT("at strength 0 the walk says nothing"), Sensor->BranchReported.Contains(Said));
    TestFalse(TEXT("precondition: the mesh is drawn"), IsLeftOut());
    Sensor->Config.ShineStrength = 1.0f;
    TestTrue(TEXT("and sensor_config.json says the strength"), ConfigText().Contains(TEXT("\"shine_strength\": 1")));
    Sensor->Config.ShineStrength = 3.0f;
    TestTrue(TEXT("which is at most 1"), ConfigText().Contains(TEXT("\"shine_strength\": 1")));
    Sensor->Config.ShineStrength = 1.0f;
    Sensor->ResolveBranchRows(*Fx.World);
    Sensor->ResolveBranchRows(*Fx.World);
    TestTrue(TEXT("above 0 it counts the material"), Sensor->BranchReported.Contains(Said));
    TestFalse(TEXT("which is drawn all the same"), IsLeftOut());

    TestEqual(TEXT("the wire is made"), URsThermalBranchPinLibrary::WireOwnRoughnessToSide(Mat, bWired), FString());
    TestTrue(TEXT("now"), bWired);
    TestTrue(TEXT("and found"), RS::Thermal::Branch::SideTakesOwnRoughness(*Mat));
    int32 ToSide = 0;
    for (int32 i = 0; FExpressionInput* In = Side->GetInput(i); ++i) { ToSide += In->Expression == Smooth ? 1 : 0; }
    TestEqual(TEXT("from the switch's own source, into one input"), ToSide, 1);
    TestEqual(TEXT("a second call finds nothing to do"), URsThermalBranchPinLibrary::WireOwnRoughnessToSide(Mat, bWired), FString());
    TestFalse(TEXT("and changes nothing"), bWired);
    return true;
}
#endif

#endif // WITH_DEV_AUTOMATION_TESTS
