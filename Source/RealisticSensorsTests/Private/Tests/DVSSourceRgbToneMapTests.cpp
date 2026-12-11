// The HDR-to-LDR tonemap (FPixelProcessingUtils::ExtractRGBFromHDR, auto-exposure included) gives, byte for byte,
// what its serial loops gave before perf fix 2 ran it in parallel chunks.
//
//   DVS.SourceRgb.ToneMapMatchesSerialReference   for images of 1, 7, 16384, 16385 and 1024x1024 pixels (one
//                                                 chunk, the chunk edge, several chunks) of HDR values spread over
//                                                 ten decades, with zeros, negatives, NaN, +Inf and denormals in
//                                                 them, an image with no pixel above the luminance floor, and a
//                                                 fixed exposure: every output pixel equals the reference's
//   DVS.SourceRgb.ReadInPlaceMatchesCopy          the source RGB step's computing (UDVSSensor::ComputeSourceRgb) on
//                                                 a landed RGBA32f frame, read in place, at 257x131 and 1024x1024, on
//                                                 the values above: its records' bytes equal today's path on a copied
//                                                 array (ConvertToLinear, then ExtractRGBFromHDR) and the verbatim
//                                                 reference; an RGBA16f frame (still widened) and pixels read in the
//                                                 capture the same; a frame of the wrong size makes no record
//   DVS.SourceRgb.UnderPoisonedRecycler           the same computing at 512x512 (the tonemap's output, the
//                                                 auto-exposure's logs and an RGBA16f frame's widen big enough to be
//                                                 recycled), with the recycler holding arrays of those sizes filled
//                                                 with the poison byte (rs.Debug.PoisonRecycledArrays): its records'
//                                                 bytes equal the copied path's with the recycler empty, and recycled
//                                                 arrays were taken (else it proves nothing)
//
// PURPOSE
// The DVS source RGB, the RGB sensor's HDR path and the depth sensor's RGB all go through this function, and the
// six_sensors golden pins their bytes. The auto-exposure is a REDUCTION (a mean of log luminance, summed in double):
// summed in another order it can round differently, and then every pixel of the frame moves. The reference below
// is the code as it was (RS 36e2091a), kept verbatim, so this fails on any change of the result, at any worker count.
// It runs under -nullrhi (the fast lane).

#include "Misc/AutomationTest.h"
#include "../TestCameraSensor.h"
#include "../TestWorkerDvsSensor.h"
#include "Core/PixelProcessingUtils.h"
#include "Core/SensorAsyncReadback.h"
#include "../TestRecycledArrays.h"
#include "Math/RandomStream.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    // ---- The reference: FPixelProcessingUtils::ComputeAutoExposure and ExtractRGBFromHDR at RS 36e2091a, verbatim ----

    float ReferenceAutoExposure(const TArray<FLinearColor>& HDRPixels)
    {
        if (HDRPixels.Num() == 0)
        {
            return 1.0f;
        }
        constexpr float Epsilon = 0.0001f;
        double SumLogLuminance = 0.0;
        int32 ValidPixels = 0;
        for (const FLinearColor& LC : HDRPixels)
        {
            float Luminance = 0.2126f * LC.R + 0.7152f * LC.G + 0.0722f * LC.B;
            if (Luminance > Epsilon)
            {
                SumLogLuminance += FMath::Loge(Luminance);
                ValidPixels++;
            }
        }
        if (ValidPixels == 0)
        {
            return 1.0f;
        }
        float AvgLogLuminance = static_cast<float>(SumLogLuminance / ValidPixels);
        float GeometricMeanLuminance = FMath::Exp(AvgLogLuminance);
        constexpr float TargetMidGray = 0.18f;
        float Exposure = TargetMidGray / (GeometricMeanLuminance * (1.0f - TargetMidGray));
        return FMath::Clamp(Exposure, 0.001f, 100.0f);
    }

    void ReferenceExtractRGB(const TArray<FLinearColor>& HDRPixels, TArray<FColor>& OutRGB, float Exposure)
    {
        if (HDRPixels.Num() == 0)
        {
            OutRGB.Empty();
            return;
        }
        float EffectiveExposure = Exposure;
        if (EffectiveExposure <= 0.0f)
        {
            EffectiveExposure = ReferenceAutoExposure(HDRPixels);
        }
        OutRGB.SetNumUninitialized(HDRPixels.Num());
        for (int32 i = 0; i < HDRPixels.Num(); i++)
        {
            const FLinearColor& LC = HDRPixels[i];
            float R = LC.R * EffectiveExposure;
            float G = LC.G * EffectiveExposure;
            float B = LC.B * EffectiveExposure;
            R = R / (1.0f + R);
            G = G / (1.0f + G);
            B = B / (1.0f + B);
            R = FMath::Pow(R, 1.0f / 2.2f);
            G = FMath::Pow(G, 1.0f / 2.2f);
            B = FMath::Pow(B, 1.0f / 2.2f);
            OutRGB[i] = FColor(
                static_cast<uint8>(FMath::Clamp(R * 255.0f, 0.0f, 255.0f)),
                static_cast<uint8>(FMath::Clamp(G * 255.0f, 0.0f, 255.0f)),
                static_cast<uint8>(FMath::Clamp(B * 255.0f, 0.0f, 255.0f)),
                255);
        }
    }

    // ---- Stimuli ----

    /** N pixels of HDR colour, log-uniform over 1e-7..1e3 per channel, with every 97th pixel one of the odd values. */
    void MakeHdr(int32 N, int32 Seed, TArray<FLinearColor>& Out)
    {
        FRandomStream Rng(Seed);
        Out.SetNumUninitialized(N);
        const float Odd[] = { 0.0f, -0.5f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                              1e-40f /* denormal */, 1e-4f /* at the luminance floor */, 65504.0f };
        for (int32 i = 0; i < N; ++i)
        {
            auto Channel = [&Rng]() { return FMath::Pow(10.0f, Rng.FRandRange(-7.0f, 3.0f)); };
            FLinearColor C(Channel(), Channel(), Channel(), 1.0f);
            if (i % 97 == 13)
            {
                const float V = Odd[(i / 97) % UE_ARRAY_COUNT(Odd)];
                ((i / 97) % 3 == 0 ? C.R : (i / 97) % 3 == 1 ? C.G : C.B) = V;
            }
            Out[i] = C;
        }
    }

    /** Whether ExtractRGBFromHDR equals the reference on Hdr with Exposure; an error names the first difference. */
    bool SameAsReference(FAutomationTestBase& T, const TCHAR* What, const TArray<FLinearColor>& Hdr, float Exposure)
    {
        TArray<FColor> Want;
        TArray<FColor> Got;
        ReferenceExtractRGB(Hdr, Want, Exposure);
        FPixelProcessingUtils::ExtractRGBFromHDR(Hdr, Got, Exposure);
        if (Got.Num() != Want.Num())
        {
            T.AddError(FString::Printf(TEXT("%s: %d pixels out, the reference gives %d"), What, Got.Num(), Want.Num()));
            return false;
        }
        int32 Diff = 0;
        int32 First = INDEX_NONE;
        for (int32 i = 0; i < Got.Num(); ++i)
        {
            if (Got[i] != Want[i])
            {
                First = First == INDEX_NONE ? i : First;
                ++Diff;
            }
        }
        if (Diff > 0)
        {
            T.AddError(FString::Printf(TEXT("%s: %d of %d pixels differ from the serial reference; first at %d: %s, want %s"),
                What, Diff, Got.Num(), First, *Got[First].ToString(), *Want[First].ToString()));
        }
        const float GotExposure = FPixelProcessingUtils::ComputeAutoExposure(Hdr);
        const float WantExposure = ReferenceAutoExposure(Hdr);
        if (FMemory::Memcmp(&GotExposure, &WantExposure, sizeof(float)) != 0)
        {
            T.AddError(FString::Printf(TEXT("%s: auto-exposure %.9g, the serial reference %.9g (not bit-equal)"), What, GotExposure, WantExposure));
            ++Diff;
        }
        return Diff == 0;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSourceRgbToneMapTest,
    "RealisticSensors.DVS.SourceRgb.ToneMapMatchesSerialReference", TestFlags)

bool FRSDVSSourceRgbToneMapTest::RunTest(const FString& Parameters)
{
    const int32 Sizes[] = { 1, 7, 16384, 16385, 1024 * 1024 };
    TArray<FLinearColor> Hdr;
    for (const int32 N : Sizes)
    {
        MakeHdr(N, 1000 + N, Hdr);
        SameAsReference(*this, *FString::Printf(TEXT("%d px, auto-exposure"), N), Hdr, 0.0f);
        SameAsReference(*this, *FString::Printf(TEXT("%d px, exposure 0.37"), N), Hdr, 0.37f);
    }

    // Nothing above the luminance floor: the auto-exposure is 1.
    Hdr.Init(FLinearColor(1e-6f, 1e-6f, 1e-6f, 1.0f), 40000);
    SameAsReference(*this, TEXT("all below the luminance floor"), Hdr, 0.0f);

    // A real-looking frame: smooth sky-to-ground ramp with a sun, 1024x1024.
    Hdr.SetNumUninitialized(1024 * 1024);
    for (int32 i = 0; i < Hdr.Num(); ++i)
    {
        const float Y = static_cast<float>(i / 1024) / 1024.0f;
        const float X = static_cast<float>(i % 1024) / 1024.0f;
        const float Sun = FMath::Square(X - 0.7f) + FMath::Square(Y - 0.2f) < 0.001f ? 5000.0f : 0.0f;
        Hdr[i] = FLinearColor(2.0f * (1.0f - Y) + 0.1f * X + Sun, 3.0f * (1.0f - Y) + 0.05f + Sun, 6.0f * (1.0f - Y) + 0.02f + Sun, 1.0f);
    }
    SameAsReference(*this, TEXT("1024x1024 sky ramp with a sun"), Hdr, 0.0f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSourceRgbReadInPlaceTest,
    "RealisticSensors.DVS.SourceRgb.ReadInPlaceMatchesCopy", TestFlags)

bool FRSDVSSourceRgbReadInPlaceTest::RunTest(const FString& Parameters)
{
    const TArray<FDVSOutputConfig> Outputs = { FDVSOutputConfig(true, TEXT("rgb"), EDVSOutputType::SourceRGB),
        FDVSOutputConfig(true, TEXT("rgb_again"), EDVSOutputType::SourceRGB) };
    FSensorTimingInfo Timing;
    Timing.FrameNumber = 3;

    /** Got's records are the two SourceRGB outputs', one payload, whose pixels are Want. */
    auto SameRecords = [this, &Outputs](const FString& Case, const FCameraFrameOutput& Got, const TArray<FColor>& Want)
    {
        if (!TestEqual(FString::Printf(TEXT("[%s] one record per SourceRGB output"), *Case), Got.Records.Num(), Outputs.Num()))
        {
            return;
        }
        TestTrue(FString::Printf(TEXT("[%s] the outputs share one payload"), *Case), &Got.Records[0].Payload.Get() == &Got.Records[1].Payload.Get());
        const TArray<FColor>& Px = Got.Records[0].Payload->GetLdr();
        int32 Diff = 0;
        int32 First = INDEX_NONE;
        if (Px.Num() == Want.Num())
        {
            for (int32 i = 0; i < Px.Num(); ++i)
            {
                if (Px[i] != Want[i]) { First = First == INDEX_NONE ? i : First; ++Diff; }
            }
        }
        if (Px.Num() != Want.Num() || Diff > 0)
        {
            AddError(FString::Printf(TEXT("[%s] %d pixels, %d differ from the copied path's %d; first at %d"), *Case, Px.Num(), Diff,
                Want.Num(), First));
        }
    };

    const FIntPoint Rasters[] = { FIntPoint(257, 131), FIntPoint(1024, 1024) };
    for (const FIntPoint Raster : Rasters)
    {
        TArray<FLinearColor> Hdr;
        MakeHdr(Raster.X * Raster.Y, 77 + Raster.X, Hdr);
        for (const ESensorReadbackFormat Format : { ESensorReadbackFormat::Hdr32f, ESensorReadbackFormat::Hdr16f })
        {
            const FSensorReadbackFrame Landed = Format == ESensorReadbackFormat::Hdr32f
                ? RealisticSensorsTests::MakeHdr32ReadbackFrame(Hdr, Raster.X, Raster.Y)
                : RealisticSensorsTests::MakeHdr16ReadbackFrame(Hdr, Raster.X, Raster.Y);
            const FString Case = FString::Printf(TEXT("%dx%d landed %s"), Raster.X, Raster.Y,
                Format == ESensorReadbackFormat::Hdr32f ? TEXT("RGBA32f, read in place") : TEXT("RGBA16f, widened"));

            // NOTE: the reference of 2026-11-15: today's path, the landed bytes copied (widened) into an array, then
            // tonemapped from it; and the verbatim serial reference above on the same array.
            TArray<FLinearColor> Copied;
            TestTrue(FString::Printf(TEXT("[%s] precondition: the frame converts"), *Case), FSensorAsyncReadback::ConvertToLinear(Landed, Copied));
            TArray<FColor> Want;
            FPixelProcessingUtils::ExtractRGBFromHDR(Copied, Want, 0.0f);
            TArray<FColor> WantSerial;
            ReferenceExtractRGB(Copied, WantSerial, 0.0f);
            TestTrue(FString::Printf(TEXT("[%s] precondition: the copied path is the serial reference's"), *Case), Want == WantSerial);

            SameRecords(Case, FRSDVSWorkerTestAccess::ComputeSourceRgb(Timing, &Landed, {}, Outputs, Raster), Want);
            if (Format == ESensorReadbackFormat::Hdr32f)
            {
                SameRecords(FString::Printf(TEXT("%dx%d read in the capture"), Raster.X, Raster.Y),
                    FRSDVSWorkerTestAccess::ComputeSourceRgb(Timing, nullptr, Copied, Outputs, Raster), Want);
            }
        }
    }

    // A landed frame of the wrong size is refused, as the widen refused it: no record.
    TArray<FLinearColor> Small;
    MakeHdr(64, 5, Small);
    FSensorReadbackFrame Short = RealisticSensorsTests::MakeHdr32ReadbackFrame(Small, 8, 8);
    Short.Bytes.SetNum(Short.Bytes.Num() - static_cast<int32>(sizeof(FLinearColor)));
    TestEqual(TEXT("[RGBA32f a pixel short] no record"),
        FRSDVSWorkerTestAccess::ComputeSourceRgb(Timing, &Short, {}, Outputs, FIntPoint(8, 8)).Records.Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSourceRgbUnderPoisonTest,
    "RealisticSensors.DVS.SourceRgb.UnderPoisonedRecycler", TestFlags)

bool FRSDVSSourceRgbUnderPoisonTest::RunTest(const FString& Parameters)
{
    const TArray<FDVSOutputConfig> Outputs = { FDVSOutputConfig(true, TEXT("rgb"), EDVSOutputType::SourceRGB) };
    FSensorTimingInfo Timing;
    Timing.FrameNumber = 5;
    const FIntPoint Raster(512, 512);
    const int32 N = Raster.X * Raster.Y;
    TArray<FLinearColor> Hdr;
    MakeHdr(N, 31, Hdr);

    for (const ESensorReadbackFormat Format : { ESensorReadbackFormat::Hdr32f, ESensorReadbackFormat::Hdr16f })
    {
        const FSensorReadbackFrame Landed = Format == ESensorReadbackFormat::Hdr32f
            ? RealisticSensorsTests::MakeHdr32ReadbackFrame(Hdr, Raster.X, Raster.Y)
            : RealisticSensorsTests::MakeHdr16ReadbackFrame(Hdr, Raster.X, Raster.Y);
        const FString Case = Format == ESensorReadbackFormat::Hdr32f ? TEXT("RGBA32f") : TEXT("RGBA16f");
        TArray<FColor> Want;
        {
            RealisticSensorsTests::FScopedRecycler Empty;
            const FCameraFrameOutput Got = FRSDVSWorkerTestAccess::ComputeSourceRgb(Timing, &Landed, {}, Outputs, Raster);
            if (TestEqual(FString::Printf(TEXT("[%s, recycler empty] one record"), *Case), Got.Records.Num(), 1))
            {
                Want = Got.Records[0].Payload->GetLdr();
            }
            // The verbatim serial reference on the copied pixels: the empty recycler's bytes are the old ones.
            TArray<FLinearColor> Copied;
            FSensorAsyncReadback::ConvertToLinear(Landed, Copied);
            TArray<FColor> Serial;
            ReferenceExtractRGB(Copied, Serial, 0.0f);
            TestTrue(FString::Printf(TEXT("[%s, recycler empty] the serial reference's bytes"), *Case), Want == Serial);
        }
        {
            RealisticSensorsTests::FScopedRecycler Poisoned(/*bPoison*/ true);
            if (!TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays exists"), Poisoned.bPoisonFound)) { return false; }
            RealisticSensorsTests::PreloadRecycler<FColor>(N, 2);         // the tonemap's output
            RealisticSensorsTests::PreloadRecycler<float>(N, 2);          // the auto-exposure's logs
            RealisticSensorsTests::PreloadRecycler<FLinearColor>(N, 2);   // an RGBA16f frame's widen
            const FCameraFrameOutput Got = FRSDVSWorkerTestAccess::ComputeSourceRgb(Timing, &Landed, {}, Outputs, Raster);
            const int64 Reused = RS::RecycledArrays::GetStats().TakesReused;
            TestTrue(FString::Printf(TEXT("[%s, recycler poisoned] the bytes with the recycler empty"), *Case),
                Got.Records.Num() == 1 && Got.Records[0].Payload->GetLdr() == Want);
            TestTrue(FString::Printf(TEXT("[%s, recycler poisoned] recycled arrays were taken (%lld; else this proves nothing)"), *Case, Reused),
                Reused >= (Format == ESensorReadbackFormat::Hdr16f ? 3 : 2));
        }
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
