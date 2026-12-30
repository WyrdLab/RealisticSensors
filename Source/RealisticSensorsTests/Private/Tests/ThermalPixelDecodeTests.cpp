// ThermalPixelDecodeTests.cpp — the per-pixel material-pass decode rule
// (RS::Thermal::DecodeMaterialPassPixel, Thermal/ThermalPixelDecode.h).
//
// The rule the sensor's readback loop runs, exercised on synthetic texels. The
// load-bearing case is the SECOND background test: on a real map the sky arrives as a
// VALID all-zero texel (measured, probe session BgProbe_1788219251), so an A-only
// validity test decodes the sky as a surface and the radiance pipeline returns the air
// temperature for it — plausible output standing in for data.
//
// A background pixel yields NO SURFACE (eps 0, F_sky 0, T NaN) plus the bBackground
// flag; turning that flag into a blackbody-sky apparent temperature is
// ComputeTemperatureField's job, not the decode's.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -run=Automation -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal; Quit"

#include "../TestThermalFrames.h"
#include "Interfaces/IPluginManager.h"
#include "Math/Float16.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Thermal/ThermalPixelDecode.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalPixelDecodeTest,
    "RealisticSensors.Thermal.PixelDecode.MaterialPass",
    TestFlags)
bool FRSThermalPixelDecodeTest::RunTest(const FString& Parameters)
{
    // (a) nothing rendered here at all — the classic invalid texel.
    {
        const RS::Thermal::FDecodedPixel D =
            RS::Thermal::DecodeMaterialPassPixel(FLinearColor(0.9f, 21.5f, 0.7f, 0.0f));
        TestTrue(TEXT("A=0 is background"), D.bBackground);
    }

    // (b) the measured sky: VALID and all-zero. Neutralization: drop the all-zero half
    //     of the test in DecodeMaterialPassPixel and this assertion goes red.
    {
        const RS::Thermal::FDecodedPixel D =
            RS::Thermal::DecodeMaterialPassPixel(FLinearColor(0.0f, 0.0f, 0.0f, 1.0f));
        TestTrue(TEXT("A=1 with RGB all zero is background"), D.bBackground);
    }

    // (c) a real surface passes through, clamped.
    {
        const RS::Thermal::FDecodedPixel D =
            RS::Thermal::DecodeMaterialPassPixel(FLinearColor(0.95f, 21.5f, 0.7f, 1.0f));
        TestFalse(TEXT("a rendered surface is not background"), D.bBackground);
        TestEqual(TEXT("eps passes through"),  D.Eps,  0.95f, 1e-6f);
        TestEqual(TEXT("T passes through"),    D.T_C,  21.5f, 1e-6f);
        TestEqual(TEXT("F_sky passes through"), D.FSky, 0.7f, 1e-6f);
    }
    {
        // Out-of-range R / B are clamped; G (a temperature) is not.
        const RS::Thermal::FDecodedPixel D =
            RS::Thermal::DecodeMaterialPassPixel(FLinearColor(1.4f, 400.0f, 1.4f, 1.0f));
        TestFalse(TEXT("still a surface"), D.bBackground);
        TestEqual(TEXT("eps clamped to 1"),   D.Eps,  1.0f, 1e-6f);
        TestEqual(TEXT("F_sky clamped to 1"), D.FSky, 1.0f, 1e-6f);
        TestEqual(TEXT("a temperature is NOT clamped"), D.T_C, 400.0f, 1e-6f);
    }

    // (d) background carries NO SURFACE: the surface fields are the sentinels every
    //     downstream consumer already skips. Both background routes agree.
    for (const FLinearColor& Px : { FLinearColor(0.0f, 0.0f, 0.0f, 0.0f),
                                    FLinearColor(0.0f, 0.0f, 0.0f, 1.0f) })
    {
        const RS::Thermal::FDecodedPixel D = RS::Thermal::DecodeMaterialPassPixel(Px);
        TestTrue(TEXT("background"), D.bBackground);
        TestEqual(TEXT("background eps is 0 (no surface)"), D.Eps, 0.0f, 1e-6f);
        TestTrue(TEXT("background surface T is NaN (no surface)"), FMath::IsNaN(D.T_C));
        TestEqual(TEXT("background F_sky is 0 (no surface)"), D.FSky, 0.0f, 1e-6f);
    }

    // A real surface never reads as background — the flag is the only thing that
    // separates "the sky" from "a cold, low-emissivity thing".
    {
        const RS::Thermal::FDecodedPixel D =
            RS::Thermal::DecodeMaterialPassPixel(FLinearColor(0.05f, 0.0f, 0.0f, 1.0f));
        TestFalse(TEXT("eps 0.05 at 0 C with F_sky 0 is a SURFACE, not background"), D.bBackground);
        TestFalse(TEXT("its surface T is a real number"), FMath::IsNaN(D.T_C));
    }

    return true;
}

// The sign of the temperature travels in B (ThermalPixelDecode.h): the engine cuts a material's emissive colour at 0,
// so G holds |T| and a surface below 0 C has 2 added to its F_sky. Read without that, every such surface was 0.0 C.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalPixelDecodeBelowZeroTest,
    "RealisticSensors.Thermal.PixelDecode.BelowZero",
    TestFlags)
bool FRSThermalPixelDecodeBelowZeroTest::RunTest(const FString& Parameters)
{
    const auto Decode = [](float R, float G, float B)
    {
        // Through the 16-bit float the render target holds.
        return RS::Thermal::DecodeMaterialPassPixel(FLinearColor(
            FFloat16(R).GetFloat(), FFloat16(G).GetFloat(), FFloat16(B).GetFloat(), 1.0f));
    };

    // Below 0 C: the material wrote (eps, |T|, F_sky + 2).
    for (const float T : { -0.01f, -0.3f, -5.0f, -5.99f, -20.0f, -45.0f })
    {
        for (const float FSky : { 0.0f, 0.3f, 1.0f })
        {
            const RS::Thermal::FDecodedPixel D = Decode(0.95f, -T, FSky + 2.0f);
            const FString What = FString::Printf(TEXT("T %.2f C, F_sky %.1f"), T, FSky);
            TestFalse(What + TEXT(": a surface"), D.bBackground);
            TestEqual(What + TEXT(": T keeps its sign"), D.T_C, T, 0.016f);
            TestEqual(What + TEXT(": F_sky to half a step of 1/512"), D.FSky, FSky, 0.001f);
            TestEqual(What + TEXT(": eps untouched"), D.Eps, 0.95f, 0.001f);
        }
    }

    // F_sky 0 below 0 C is B = 2; a blended material may round that down. Read from B >= 2, this was +5 C.
    TestEqual(TEXT("B = 1.999 is still below 0 C"), Decode(0.95f, 5.0f, 1.999f).T_C, -5.0f, 0.0f);

    // 0 C and above: the bytes are what they always were, up to an F_sky of exactly 1.
    {
        const RS::Thermal::FDecodedPixel D = Decode(0.95f, 0.0f, 0.5f);
        TestFalse(TEXT("0 C is a surface"), D.bBackground);
        TestEqual(TEXT("0 C reads 0"), D.T_C, 0.0f, 0.0f);
        TestEqual(TEXT("0 C: F_sky passes through"), D.FSky, 0.5f, 0.0f);
    }
    {
        const RS::Thermal::FDecodedPixel D = Decode(0.95f, 21.5f, 1.0f);
        TestEqual(TEXT("B = 1 is an open sky over a surface above 0 C"), D.T_C, 21.5f, 0.0f);
        TestEqual(TEXT("B = 1: F_sky 1"), D.FSky, 1.0f, 0.0f);
    }

    // A material that writes the channels itself (no MF_ThermalEncode) decodes as before: what the engine's cut
    // leaves of a surface below 0 C, G = 0 beside a plain F_sky, is 0 C.
    {
        const RS::Thermal::FDecodedPixel D = Decode(0.95f, 0.0f, 0.7f);
        TestEqual(TEXT("an old-layout pixel cut at 0 reads 0"), D.T_C, 0.0f, 0.0f);
        TestEqual(TEXT("an old-layout pixel: F_sky passes through"), D.FSky, 0.7f, 0.001f);
    }
    return true;
}

// A mirroring pixel (RS ADR-0060): B carries the reflected radiance's place in 4..8 (T >= 0) or 8..16 (T < 0).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalPixelDecodeMirrorTest,
    "RealisticSensors.Thermal.PixelDecode.Mirror",
    TestFlags)
bool FRSThermalPixelDecodeMirrorTest::RunTest(const FString& Parameters)
{
    // RsThermalEncodeMirrorPixel, held to its text below, through the 16-bit float the render target holds; Fog is what a
    // see-through surface's colour is multiplied by on its way out (Content/Python/thermal_scene_build.py).
    using RS::Thermal::ReflectedPlace;
    constexpr float Step = 0.0009765625f;
    const auto Through = [](const float T, const float Place, const float Fog = 1.0f, const float Knee = 1.0f)
    {
        const FLinearColor Px = RealisticSensorsTests::ThermalMirrorPixel(T, 0.6f, Place, Knee);
        return RS::Thermal::DecodeMaterialPassPixel(FLinearColor(FFloat16(Px.R * Fog).GetFloat(),
            FFloat16(Px.G * Fog).GetFloat(), FFloat16(Px.B * Fog).GetFloat(), 1.0f));
    };
    int32 Wrong = 0;
    float Worst = 0.0f;
    for (const float T : { -45.0f, -0.01f, 0.0f, 0.01f, 21.5f, 80.0f })
    {
        for (const float Fog : { 1.0f, 1.00006103515625f, 0.9999f })
        {
            for (int32 i = 0; i <= 4096; ++i)
            {
                const float Place = static_cast<float>(i) / 4096.0f;
                const RS::Thermal::FDecodedPixel D = Through(T, Place, Fog);
                Wrong += D.bBackground || !FMath::IsNaN(D.FSky) || FMath::Abs(D.T_C - T) > 0.07f || (T < 0.0f) != (D.T_C < 0.0f)
                    || FMath::Abs(D.Eps - 0.6f) > 0.001f ? 1 : 0;
                Worst = FMath::Max(Worst, FMath::Abs(D.Reflected - Place));
            }
        }
    }
    TestEqual(TEXT("every place, on both sides of 0 C and through the fog factor: a mirroring surface, its temperature's sign kept"), Wrong, 0);
    TestTrue(*FString::Printf(TEXT("the place to two steps of 1/1024 (worst %.5f)"), Worst), Worst < 2.0f * Step);

    // With something hot around the stored place bends: fine steps up to the bend, coarse ones above it.
    TestEqual(TEXT("the bend lies at five eighths of the steps"), ReflectedPlace(0.625f, 0.25f), 0.25f);
    TestEqual(TEXT("half of the fine steps is half the way to it"), ReflectedPlace(0.3125f, 0.25f), 0.125f);
    TestEqual(TEXT("half of the coarse ones half the way on"), ReflectedPlace(0.8125f, 0.25f), 0.625f);
    int32 Lost = 0, Falls = 0, Moved = 0;
    float WorstSteps = 0.0f;
    for (const float T : { -45.0f, -0.01f, 0.0f, 21.5f })
    {
        for (const float Knee : { 0.1f, 0.24f, 0.6f })
        {
            float Last = 0.0f;
            for (int32 i = 0; i <= 4096; ++i)
            {
                const float Place = static_cast<float>(i) / 4096.0f;
                const RS::Thermal::FDecodedPixel D = Through(T, Place, 1.0f, Knee);
                const float Back = ReflectedPlace(D.Reflected, Knee);
                Lost += D.bBackground || !FMath::IsNaN(D.FSky) || (T < 0.0f) != (D.T_C < 0.0f) ? 1 : 0;
                Falls += Back < Last ? 1 : 0;
                WorstSteps = FMath::Max(WorstSteps, FMath::Abs(Back - Place) / (Step * (Place <= Knee ? Knee / 0.625f : (1.0f - Knee) / 0.375f)));
                Last = Back;
            }
        }
        // 1: nothing hot; 0: never set.
        for (const float None : { 1.0f, 0.0f })
        {
            for (int32 i = 0; i <= 4096; ++i)
            {
                const float Place = static_cast<float>(i) / 4096.0f, X = FMath::Clamp(Place, Step, 1.0f - Step);
                const float B = FFloat16(T < 0.0f ? 8.0f + 8.0f * X : 4.0f + 4.0f * X).GetFloat();
                Moved += ReflectedPlace(Through(T, Place, 1.0f, None).Reflected, None) != (T < 0.0f ? (B - 8.0f) / 8.0f : (B - 4.0f) / 4.0f) ? 1 : 0;
            }
        }
    }
    TestEqual(TEXT("bent: every place is a mirroring surface's, its temperature's sign kept"), Lost, 0);
    TestEqual(TEXT("bent: a warmer place never comes back colder"), Falls, 0);
    TestTrue(*FString::Printf(TEXT("bent: the place to one step of its piece (worst %.4f)"), WorstSteps), WorstSteps < 1.01f);
    TestEqual(TEXT("without a bend every place comes back bit for bit as the stored one"), Moved, 0);

    // The other layouts read no place, up to the top of theirs.
    for (const float B : { 0.0f, 0.5f, 1.0f, 2.0f, 2.5f, 3.0f })
    {
        TestTrue(*FString::Printf(TEXT("B = %.1f is a sky view"), B),
            FMath::IsNaN(RS::Thermal::DecodeMaterialPassPixel(FLinearColor(0.6f, 5.0f, B, 1.0f)).Reflected));
    }

    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("RealisticSensors"));
    FString Shader;
    TestTrue(TEXT("ThermalPixelEncode.ush was read"), Plugin.IsValid()
        && FFileHelper::LoadFileToString(Shader, *(Plugin->GetBaseDir() / TEXT("Shaders/Private/ThermalPixelEncode.ush"))));
    for (const FString& Want : { FString(TEXT("const float Step = 0.0009765625;")), FString(TEXT("clamp(Stored, Step, 1.0 - Step)")),
                                 FString(TEXT("T_C < 0.0 ? 8.0 + 8.0 * X : 4.0 + 4.0 * X")),
                                 FString::Printf(TEXT("const float FineShare = %.3f;"), RS::Thermal::Mirror::FineShare),
                                 FString(TEXT("float Stored = Reflected;")), FString(TEXT("if (Knee > 0.0 && Knee < 1.0)")),
                                 FString(TEXT("Stored = Reflected <= Knee ? Reflected * FineShare / Knee")),
                                 FString(TEXT(": FineShare + (Reflected - Knee) * (1.0 - FineShare) / (1.0 - Knee);")) })
    {
        TestTrue(*FString::Printf(TEXT("the shader says '%s'"), *Want), Shader.Contains(Want, ESearchCase::CaseSensitive));
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
