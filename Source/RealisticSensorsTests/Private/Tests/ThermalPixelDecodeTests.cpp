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

#include "Math/Float16.h"
#include "Misc/AutomationTest.h"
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

#endif // WITH_DEV_AUTOMATION_TESTS
