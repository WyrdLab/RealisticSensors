// ThermalPictureLoopsTests.cpp — the thermal capture's whole-picture loops on several cores give the serial loop's
// bytes (CameraSensors/Segmentation/Thermal/ThermalPictureLoops.h).
//
// The sensor's decode, radiance balance and heating rate walk the picture with RS::ForEachPixelParallel. Each test
// runs the production whole-picture function and, beside it, a plain serial loop over the SAME per-pixel body the
// walk calls, and compares every output array bit for bit (memcmp: NaN payloads included). The picture is 199 x 171
// = 34,029 pixels: two full chunks of the engine path's 16,384 pixels and a short third one, so the split does not
// divide evenly. Both runs start from different filler values, so a pixel the walk skipped shows as a difference.
//
//   PictureLoops.TemperatureField  background, undrawn (NaN surface, no background) and surface pixels (opaque, grey,
//                                  low emissivity, below zero), in R-grey and R-band, with and without the per-tilt
//                                  sky table, with a sky-view array shorter than the picture (the fallback factor)
//                                  and with no background mask (stencil mode)
//   PictureLoops.HeatingRate       with and without a previous picture, NaN in either picture
//   PictureLoops.Decode            the material pass (nothing drawn, the all-zero sky, surfaces above and below zero,
//                                  a NaN channel) and the id pass (negative, background, ids, NaN, +Inf)
//
// Each asserts the walk took the engine's path (the game thread is outside a frame's compute), the path the sensor's
// export takes.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.PictureLoops;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "CameraSensors/Segmentation/Thermal/ThermalPictureLoops.h"
#include "Core/PixelParallel.h"
#include "Thermal/MaterialTypeId.h"
#include "Thermal/ThermalPixelDecode.h"
#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr int32 PicW = 199, PicH = 171, PicN = PicW * PicH;
    static_assert(PicN > 2 * RS::PixelLoop::EnginePixelsPerChunk && PicN % RS::PixelLoop::EnginePixelsPerChunk != 0,
                  "more than two chunks, the last one short");

    const float NaN = std::numeric_limits<float>::quiet_NaN();

    /** A fixed pseudo-random value per pixel and channel, in [0, 1). */
    float Hash01(int32 I, int32 Channel)
    {
        uint32 X = uint32(I) * 0x9E3779B1u ^ uint32(Channel + 1) * 0x85EBCA77u;
        X ^= X >> 15; X *= 0x2C1B3C6Du; X ^= X >> 12; X *= 0x297A2D39u; X ^= X >> 15;
        return float(X >> 8) * (1.0f / 16777216.0f);
    }

    /** True when the two arrays hold the same bytes. */
    template <typename T>
    bool SameBytes(const TArray<T>& A, const TArray<T>& B)
    {
        return A.Num() == B.Num() && FMemory::Memcmp(A.GetData(), B.GetData(), sizeof(T) * A.Num()) == 0;
    }

    /** Arrays sized to PicN and filled with Filler, so an unwritten pixel cannot match the other run's. */
    template <typename T>
    TArray<T> Filled(T Filler)
    {
        TArray<T> A;
        A.Init(Filler, PicN);
        return A;
    }

    /** The radiance inputs: a fixed mix of background, undrawn and surface pixels. */
    struct FFieldInputs
    {
        TArray<float> T_surface, Eps, SkyView;
        TArray<bool> Background;
    };

    FFieldInputs MakeFieldInputs()
    {
        FFieldInputs In;
        In.T_surface.SetNumUninitialized(PicN);
        In.Eps.SetNumUninitialized(PicN);
        In.SkyView.SetNumUninitialized(PicN);
        In.Background.SetNumUninitialized(PicN);
        int32 Count[4] = {};
        for (int32 i = 0; i < PicN; ++i)
        {
            const int32 Kind = int32(Hash01(i, 0) * 4.0f);   // 0 background, 1 undrawn, 2-3 surface
            ++Count[Kind];
            In.Background[i] = (Kind == 0);
            In.T_surface[i] = (Kind <= 1) ? NaN : -30.0f + 90.0f * Hash01(i, 1);
            const float E = Hash01(i, 2);
            In.Eps[i] = (Kind <= 1) ? 0.0f : (E < 0.3f ? 1.0f : E < 0.5f ? 0.995f : 0.05f + 0.9f * Hash01(i, 3));
            In.SkyView[i] = (Kind <= 1) ? 0.0f : Hash01(i, 4);
        }
        check(Count[0] > 0 && Count[1] > 0 && Count[2] + Count[3] > 0);
        return In;
    }

    /** The picture's fixed values for one radiance model. */
    RS::Thermal::FTemperatureFieldSetup MakeSetup(const FThermalRadianceModel& Radiance, bool bTiltTable)
    {
        RS::Thermal::FTemperatureFieldSetup Setup;
        Setup.Radiance = &Radiance;
        Setup.bHaveTiltTable = bTiltTable;
        for (int32 j = 0; j < RS::Thermal::TiltTableEntries; ++j)
        {
            Setup.SkyEndpointByTilt[j] = Radiance.EnvEndpoint(-45.0f + 1.5f * float(j));
        }
        Setup.SkyEndpoint = Radiance.EnvEndpoint(-40.0f);
        Setup.AirEndpoint = Radiance.EnvEndpoint(18.0f);
        Setup.GroundEndpoint = Radiance.EnvEndpoint(27.0f);
        Setup.BackgroundTemperatureC = -41.25f;
        Setup.FallbackSkyView = 0.8f;
        return Setup;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalPictureLoopsTemperatureFieldTest,
    "RealisticSensors.Thermal.PictureLoops.TemperatureField",
    TestFlags)
bool FRSThermalPictureLoopsTemperatureFieldTest::RunTest(const FString& Parameters)
{
    const FFieldInputs In = MakeFieldInputs();
    FThermalRadianceModel Grey;
    Grey.InitRGrey();
    FThermalRadianceModel Band;
    Band.InitRBand(8.0f, 14.0f);

    TArray<float> ShortSkyView = In.SkyView;
    ShortSkyView.SetNum(PicN - 1000);   // the last 1,000 pixels take the fallback factor
    const TArray<bool> NoBackground;  // stencil mode: no mask

    struct FCase { const TCHAR* Name; const FThermalRadianceModel* Model; bool bTilt; const TArray<float>* SkyView;
                   const TArray<bool>* Background; };
    const FCase Cases[] = {
        { TEXT("R-grey, tilt table"),             &Grey, true,  &In.SkyView,   &In.Background },
        { TEXT("R-grey, no tilt table"),          &Grey, false, &In.SkyView,   &In.Background },
        { TEXT("R-band, tilt table"),             &Band, true,  &In.SkyView,   &In.Background },
        { TEXT("R-band, short sky-view array"),   &Band, true,  &ShortSkyView, &In.Background },
        { TEXT("R-grey, no background mask"),     &Grey, true,  &In.SkyView,   &NoBackground },
    };
    for (const FCase& C : Cases)
    {
        const RS::Thermal::FTemperatureFieldSetup Setup = MakeSetup(*C.Model, C.bTilt);

        TArray<float> SerialT = Filled(1.0f), SerialD = Filled(1.0f);
        TArray<bool> SerialV = Filled(false);
        const RS::Thermal::FTemperatureFieldArrays Serial{
            In.T_surface, In.Eps, *C.SkyView, *C.Background, SerialT, SerialD, SerialV };
        for (int32 i = 0; i < PicN; ++i)
        {
            RS::Thermal::TemperatureFieldPixel(i, Setup, Serial);
        }

        TArray<float> WalkT = Filled(2.0f), WalkD = Filled(2.0f);
        TArray<bool> WalkV = Filled(true);
        RS::Thermal::TemperatureFieldPixels(Setup, RS::Thermal::FTemperatureFieldArrays{
            In.T_surface, In.Eps, *C.SkyView, *C.Background, WalkT, WalkD, WalkV });
        TestTrue(FString::Printf(TEXT("%s: the walk took the engine's path"), C.Name),
                 RS::PixelLoop::GetLastPathOnThisThread() == RS::PixelLoop::EPath::Engine);

        TestTrue(FString::Printf(TEXT("%s: apparent temperature, same bytes"), C.Name), SameBytes(SerialT, WalkT));
        TestTrue(FString::Printf(TEXT("%s: apparent minus surface, same bytes"), C.Name), SameBytes(SerialD, WalkD));
        TestTrue(FString::Printf(TEXT("%s: valid mask, same values"), C.Name), SerialV == WalkV);

        // The picture holds what the loop is for: sky, no data, and surfaces that went through the balance.
        int32 Sky = 0, Undrawn = 0, Balanced = 0;
        for (int32 i = 0; i < PicN; ++i)
        {
            Sky += (WalkT[i] == Setup.BackgroundTemperatureC && FMath::IsNaN(WalkD[i])) ? 1 : 0;
            Undrawn += (!WalkV[i] && FMath::IsNaN(WalkT[i])) ? 1 : 0;
            Balanced += (WalkV[i] && FMath::IsFinite(WalkD[i]) && WalkD[i] != 0.0f) ? 1 : 0;
        }
        TestTrue(FString::Printf(TEXT("%s: background pixels read the sky (%d)"), C.Name, Sky),
                 C.Background->Num() == PicN ? Sky > 0 : Sky == 0);
        TestTrue(FString::Printf(TEXT("%s: undrawn pixels are NaN and invalid (%d)"), C.Name, Undrawn), Undrawn > 0);
        TestTrue(FString::Printf(TEXT("%s: surfaces moved by the reflected term (%d)"), C.Name, Balanced), Balanced > 0);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalPictureLoopsHeatingRateTest,
    "RealisticSensors.Thermal.PictureLoops.HeatingRate",
    TestFlags)
bool FRSThermalPictureLoopsHeatingRateTest::RunTest(const FString& Parameters)
{
    TArray<float> Temperature, Previous;
    Temperature.SetNumUninitialized(PicN);
    Previous.SetNumUninitialized(PicN);
    for (int32 i = 0; i < PicN; ++i)
    {
        Temperature[i] = Hash01(i, 5) < 0.1f ? NaN : -20.0f + 70.0f * Hash01(i, 6);
        Previous[i] = Hash01(i, 7) < 0.1f ? NaN : Temperature[i] + (Hash01(i, 8) - 0.5f);
    }
    for (const bool bHavePrevious : { true, false })
    {
        const float DtMin = bHavePrevious ? 0.37f : 0.0f;
        TArray<float> Serial = Filled(1.0f);
        for (int32 i = 0; i < PicN; ++i)
        {
            RS::Thermal::HeatingRatePixel(i, Temperature, Previous, bHavePrevious, DtMin, Serial);
        }
        TArray<float> Walk = Filled(2.0f);
        RS::Thermal::HeatingRatePixels(Temperature, Previous, bHavePrevious, DtMin, Walk);
        TestTrue(TEXT("the walk took the engine's path"),
                 RS::PixelLoop::GetLastPathOnThisThread() == RS::PixelLoop::EPath::Engine);
        TestTrue(FString::Printf(TEXT("heating rate, same bytes (previous picture: %d)"), bHavePrevious ? 1 : 0),
                 SameBytes(Serial, Walk));
        int32 Finite = 0;
        for (const float R : Walk) { Finite += FMath::IsFinite(R) ? 1 : 0; }
        TestTrue(TEXT("rates where both pictures have a value, none without a previous picture"),
                 bHavePrevious ? (Finite > 0 && Finite < PicN) : Finite == 0);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalPictureLoopsDecodeTest,
    "RealisticSensors.Thermal.PictureLoops.Decode",
    TestFlags)
bool FRSThermalPictureLoopsDecodeTest::RunTest(const FString& Parameters)
{
    TArray<FLinearColor> Pass, IdPass;
    Pass.SetNumUninitialized(PicN);
    IdPass.SetNumUninitialized(PicN);
    const float IdSamples[] = { -1.0f, 0.0f, 0.4f, 1.0f, 2.6f, 7.0f, NaN, std::numeric_limits<float>::infinity() };
    for (int32 i = 0; i < PicN; ++i)
    {
        const int32 Kind = int32(Hash01(i, 9) * 7.0f);
        const float E = Hash01(i, 10), T = 60.0f * Hash01(i, 11), F = Hash01(i, 12);
        switch (Kind)
        {
            case 0:  Pass[i] = FLinearColor(E, T, F, 0.0f); break;           // nothing drawn
            case 1:  Pass[i] = FLinearColor(0.0f, 0.0f, 0.0f, 1.0f); break;  // the all-zero sky
            case 2:  Pass[i] = FLinearColor(E, T, F, 1.0f); break;           // a surface above zero
            case 3:  Pass[i] = FLinearColor(E, T, F + 2.0f, 1.0f); break;    // a surface below zero
            case 4:  Pass[i] = FLinearColor(E, T, 4.0f + 4.0f * F, 1.0f); break;   // a mirroring surface above zero
            case 5:  Pass[i] = FLinearColor(E, T, 8.0f + 8.0f * F, 1.0f); break;   // one below zero
            default: Pass[i] = FLinearColor(NaN, T, F, 1.0f); break;         // a NaN channel
        }
        const float S = IdSamples[int32(Hash01(i, 13) * float(UE_ARRAY_COUNT(IdSamples)))];
        IdPass[i] = FLinearColor(S, S, S, 1.0f);
    }

    TArray<float> SerialEps = Filled(1.0f), SerialT = Filled(1.0f), SerialF = Filled(1.0f), SerialR = Filled(1.0f);
    TArray<bool> SerialB = Filled(false);
    TArray<float> SerialId = Filled(1.0f);
    for (int32 i = 0; i < PicN; ++i)
    {
        const RS::Thermal::FDecodedPixel D = RS::Thermal::DecodeMaterialPassPixel(Pass[i]);
        SerialEps[i] = D.Eps;
        SerialT[i] = D.T_C;
        SerialF[i] = D.FSky;
        SerialR[i] = D.Reflected;
        SerialB[i] = D.bBackground;
        SerialId[i] = (float)RS::MaterialTypeId::DecodeIdSample(IdPass[i].R);
    }

    TArray<float> WalkEps = Filled(2.0f), WalkT = Filled(2.0f), WalkF = Filled(2.0f), WalkR = Filled(2.0f);
    TArray<bool> WalkB = Filled(true);
    RS::Thermal::DecodeMaterialPassPicture(Pass, WalkEps, WalkT, WalkF, WalkB, &WalkR);
    TestTrue(TEXT("material pass: the walk took the engine's path"),
             RS::PixelLoop::GetLastPathOnThisThread() == RS::PixelLoop::EPath::Engine);
    TArray<float> WalkId = Filled(2.0f);
    RS::Thermal::DecodeIdPassPicture(IdPass, WalkId);
    TestTrue(TEXT("id pass: the walk took the engine's path"),
             RS::PixelLoop::GetLastPathOnThisThread() == RS::PixelLoop::EPath::Engine);

    TestTrue(TEXT("emissivity, same bytes"), SameBytes(SerialEps, WalkEps));
    TestTrue(TEXT("surface temperature, same bytes"), SameBytes(SerialT, WalkT));
    TestTrue(TEXT("sky-view factor, same bytes"), SameBytes(SerialF, WalkF));
    TestTrue(TEXT("reflected radiance's place, same bytes"), SameBytes(SerialR, WalkR));
    TestTrue(TEXT("background mask, same values"), SerialB == WalkB);
    TestTrue(TEXT("material id, same bytes"), SameBytes(SerialId, WalkId));

    int32 Background = 0, BelowZero = 0;
    for (int32 i = 0; i < PicN; ++i)
    {
        Background += WalkB[i] ? 1 : 0;
        BelowZero += (!WalkB[i] && WalkT[i] < 0.0f) ? 1 : 0;
    }
    TestTrue(TEXT("the picture holds background and surfaces below zero"),
             Background > 0 && Background < PicN && BelowZero > 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
