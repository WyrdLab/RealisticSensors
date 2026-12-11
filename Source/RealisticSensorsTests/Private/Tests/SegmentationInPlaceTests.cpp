// SegmentationInPlaceTests.cpp — the segmentation sensor's frame computing reads its two passes where they landed
// (testbed perf 4 step 2), and its images are the bytes the old computation made from a widened copy.
//
// PURPOSE
// USemanticSegmentationSensor::ComputeFrame took each landed pass (RGBA16f, or RGBA32f) and widened the whole
// picture into a TArray<FLinearColor> (FSensorAsyncReadback::ConvertToLinear) before reading one to three channels of
// it. It now reads each pixel from the landed bytes, widened one at a time by the same call. These pin that the
// result is the old one, byte for byte: the reference below is the old computation written out (the widen, the
// stencil and decode expressions, the three per-stencil tables, the packing in output order).
//
//   Segmentation.InPlace.EveryHalfBitPattern
//       A 256x256 RGBA16f class pass whose pixel i holds the half bit pattern i in R (NaN, infinities, negatives
//       and denormals included, as bit patterns): every class-id pixel is the reference's stencil.
//   Segmentation.InPlace.Hdr32fRoundingEdges
//       An RGBA32f class pass of floats a few ULP either side of every k/255 and (k + 0.5)/255 (k = 0..255), with
//       negatives, values above 1, +-0, +-Inf, quiet, signalling and negative NaN: every class-id pixel is the
//       reference's stencil.
//   Segmentation.InPlace.WholeFrameMatchesOldComputation
//       Whole frames through ComputeFrame, at 16x16 and at 131x129 (16,899 pixels: not a multiple of the 16,384-pixel
//       range), class pass RGBA16f and RGBA32f, for every combination that changes which images are made: colorized
//       off / an output / the live view only / both, class id off / on (listed twice: one payload), instance off /
//       stencil draws (RS ADR-0052) twice with an RGBA16f or an RGBA32f second picture, or once / listed with instance
//       output off. Tables with remapped classes and class-0 stencils; instance tables whose
//       numbers have classes, none, or no entry, and the class-only high byte. Every record's channel, encoding and
//       pixels, their order, and the live view's pixels equal the reference's (the lookup written out for draws).
//   Segmentation.InPlace.UnderPoisonedRecycler
//       Whole frames at 512x512 (every image and the stencil array big enough to be recycled), for the combinations
//       that change which arrays are taken: computed once with the recycler empty and once with it holding arrays of
//       every size the frame takes, filled with the poison byte (rs.Debug.PoisonRecycledArrays): both equal the
//       reference, and the second took recycled arrays (else it proves nothing).
//   Segmentation.InPlace.RefusedInputs
//       A 0x0 class pass, one with a byte too few or too many, one of the wrong format: nothing is made, as the
//       widen refused them, for both decodes (a frame drawn twice, its good second picture given, so the class pass is
//       what is refused; and a frame drawn at rest). A frame drawn twice whose second picture is of the wrong size or
//       format: nothing is made (no class can be read from half a number; RS ADR-0052).
//
// WHAT IS DRIVEN
// ComputeFrame itself, with inputs built here (FRSSegInPlaceTestAccess, a friend of the sensor): it is a pure
// function of its input, so no sensor, world or worker is needed. Outside a frame's compute its loops are the
// engine's ParallelFor.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Segmentation.InPlace;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Core/SensorAsyncReadback.h"
#include "../TestRecycledArrays.h"

#include <cmath>
#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

/** Calls the sensor's private ComputeFrame on an input built from public pieces. */
struct FRSSegInPlaceTestAccess
{
    static FCameraFrameOutput Compute(const FSegCapturedFrame& Captured, bool bVisualize, FIntPoint Raster,
        const FSensorReadbackFrame& ClassPass, const FSensorReadbackFrame* InstancePass)
    {
        USemanticSegmentationSensor::FSegFrameInput In;
        In.Timing.FrameNumber = 7;
        In.Captured = Captured;
        In.Raster = Raster;
        In.bVisualize = bVisualize;
        In.ClassPass = ClassPass;
        if (InstancePass)
        {
            In.InstancePass = *InstancePass;
        }
        return USemanticSegmentationSensor::ComputeFrame(MoveTemp(In));
    }
};

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    // ---- NOTE: the reference of 2026-11-15: USemanticSegmentationSensor::ComputeFrame at RS 2b28350b, written out
    // ---- (FSensorAsyncReadback::ConvertToLinear's widen, ExtractClassIDs, ColorizeFromClassIDs, PrepareClassIDPixels,
    // ---- GenerateInstancePixels and the packing loop), serial. The dual-pass decode it held is replaced (2026-11-18)
    // ---- by the lookup of a frame drawn with instances (RS ADR-0052), written out the same way (RefLookup).

    /** ConvertToLinear: Hdr16f widened by FLinearColor(FFloat16Color), Hdr32f copied; anything else refused. */
    bool RefWiden(const FSensorReadbackFrame& Frame, TArray<FLinearColor>& Out)
    {
        const int32 NumPixels = Frame.Width * Frame.Height;
        if (Frame.Format == ESensorReadbackFormat::Hdr32f)
        {
            if (Frame.Bytes.Num() != NumPixels * static_cast<int32>(sizeof(FLinearColor)))
            {
                Out.Empty();
                return false;
            }
            Out.SetNumUninitialized(NumPixels);
            FMemory::Memcpy(Out.GetData(), Frame.Bytes.GetData(), Frame.Bytes.Num());
            return true;
        }
        if (Frame.Format != ESensorReadbackFormat::Hdr16f || Frame.Bytes.Num() != NumPixels * static_cast<int32>(sizeof(FFloat16Color)))
        {
            Out.Empty();
            return false;
        }
        const FFloat16Color* Src = reinterpret_cast<const FFloat16Color*>(Frame.Bytes.GetData());
        Out.SetNumUninitialized(NumPixels);
        for (int32 i = 0; i < NumPixels; ++i) { Out[i] = FLinearColor(Src[i]); }
        return true;
    }

    uint8 RefDecode8(float V)
    {
        return static_cast<uint8>(FMath::RoundToInt(FMath::Clamp(V * 255.0f, 0.0f, 255.0f)));
    }

    struct FRefRecord
    {
        FString Channel;
        ESensorPixelEncoding Encoding = ESensorPixelEncoding::None;
        TArray<FColor> Pixels;
    };

    struct FRefOutput
    {
        TArray<FRefRecord> Records;
        bool bVisualization = false;
        TArray<FColor> Visualization;
    };

    FRefOutput RefCompute(const FSegCapturedFrame& Captured, bool bVisualize, const FSensorReadbackFrame& ClassPass,
        const FSensorReadbackFrame* InstancePass)
    {
        FRefOutput Out;
        const FSegFrameTables& Tables = Captured.Tables;
        const FSegFrameSettings& Settings = Captured.Settings;
        TArray<FLinearColor> Hdr;
        if (!RefWiden(ClassPass, Hdr))
        {
            return Out;
        }
        TArray<uint8> Stencils;
        Stencils.SetNumUninitialized(Hdr.Num());
        for (int32 i = 0; i < Hdr.Num(); ++i) { Stencils[i] = RefDecode8(Hdr[i].R); }

        // RS ADR-0052, the lookup: number = low + 256 x high (high from the second picture, 0 with one draw); high 255:
        // class = low, no instance; else the instance tables' class of the number, 0 with no entry (no instance).
        const bool bLookup = Settings.InstanceDraws > 0;
        TArray<uint8> LookupClass;
        TArray<FColor> LookupInstance;
        if (bLookup)
        {
            TArray<FLinearColor> SecondHdr;
            if (!Tables.InstanceTables.IsValid()
                || (Settings.InstanceDraws == 2 && !(InstancePass && RefWiden(*InstancePass, SecondHdr) && SecondHdr.Num() == Hdr.Num())))
            {
                return Out;
            }
            const TArray<uint8>& ClassOf = Tables.InstanceTables->ClassOfInstance;
            for (int32 i = 0; i < Hdr.Num(); ++i)
            {
                const uint8 Low = Stencils[i];
                const uint8 High = Settings.InstanceDraws == 2 ? RefDecode8(SecondHdr[i].R) : 0;
                const int32 Number = Low + 256 * High;
                const uint8 Class = High == 255 ? Low : (ClassOf.IsValidIndex(Number) ? ClassOf[Number] : 0);
                LookupClass.Add(Class);
                LookupInstance.Add(High != 255 && Class != 0 ? FColor(Class, High, Low, 255) : FColor(0, 0, 0, 255));
            }
        }
        const auto ClassAt = [&](int32 i) { return bLookup ? LookupClass[i] : Tables.ClassOfStencil[Stencils[i]]; };

        bool bNeedColorized = bVisualize;
        bool bNeedClassID = false;
        bool bInstanceListed = false;
        for (const FSemanticOutputConfig& O : Settings.Outputs)
        {
            if (O.IsValid())
            {
                bNeedColorized |= O.OutputType == ESemanticOutputType::Colorized;
                bNeedClassID |= O.OutputType == ESemanticOutputType::ClassID;
                bInstanceListed |= O.OutputType == ESemanticOutputType::InstanceID;
            }
        }
        TArray<FColor> Colorized, ClassId, Instance;
        if (bNeedColorized)
        {
            for (int32 i = 0; i < Stencils.Num(); ++i) { Colorized.Add(Tables.ClassColor[ClassAt(i)]); }
        }
        if (bNeedClassID)
        {
            for (int32 i = 0; i < Stencils.Num(); ++i) { const uint8 C = ClassAt(i); ClassId.Add(FColor(C, C, C, 255)); }
        }
        if (Settings.bEnableInstanceOutput && bInstanceListed)
        {
            if (bLookup)
            {
                Instance = LookupInstance;
            }
            // else drawn at rest: no instance image
        }

        TSet<ESemanticOutputType> Made;
        for (const FSemanticOutputConfig& O : Settings.Outputs)
        {
            if (!O.IsValid())
            {
                continue;
            }
            const TArray<FColor>* Source = nullptr;
            ESensorPixelEncoding Encoding = ESensorPixelEncoding::None;
            switch (O.OutputType)
            {
                case ESemanticOutputType::ClassID: Source = &ClassId; Encoding = ESensorPixelEncoding::SegClassId; break;
                case ESemanticOutputType::InstanceID:
                    if (!Settings.bEnableInstanceOutput) { continue; }
                    Source = &Instance; Encoding = ESensorPixelEncoding::SegInstanceId; break;
                case ESemanticOutputType::Colorized: Source = &Colorized; Encoding = ESensorPixelEncoding::Bgra8FalseColor; break;
            }
            if (!Made.Contains(O.OutputType))
            {
                if (!Source || Source->Num() == 0)
                {
                    continue;
                }
                Made.Add(O.OutputType);
            }
            Out.Records.Add(FRefRecord{ O.Subfolder, Encoding, *Source });
        }
        if (bVisualize && Colorized.Num() > 0)
        {
            Out.bVisualization = true;
            Out.Visualization = Colorized;
        }
        return Out;
    }

    // ---- The comparison ----

    /** Whether Got equals Want: the records' count, order, channels, encodings and pixels, and the live view. Each
     *  difference is an error naming Case; the first differing pixel of a record is named. */
    bool SameAsReference(FAutomationTestBase& T, const FString& Case, const FCameraFrameOutput& Got, const FRefOutput& Want)
    {
        bool bSame = true;
        if (Got.Records.Num() != Want.Records.Num())
        {
            T.AddError(FString::Printf(TEXT("[%s] %d records, the reference makes %d"), *Case, Got.Records.Num(), Want.Records.Num()));
            bSame = false;
        }
        for (int32 r = 0; r < FMath::Min(Got.Records.Num(), Want.Records.Num()); ++r)
        {
            const FCameraFrameRecord& G = Got.Records[r];
            const FRefRecord& W = Want.Records[r];
            if (G.Channel != W.Channel || G.Encoding != W.Encoding || G.Payload->GetKind() != ESensorRecordKind::LdrImage)
            {
                T.AddError(FString::Printf(TEXT("[%s] record %d is %s, the reference's %s"), *Case, r, *G.Channel, *W.Channel));
                bSame = false;
                continue;
            }
            const TArray<FColor>& Px = G.Payload->GetLdr();
            if (Px.Num() != W.Pixels.Num())
            {
                T.AddError(FString::Printf(TEXT("[%s] record %d (%s): %d pixels, the reference %d"), *Case, r, *W.Channel, Px.Num(), W.Pixels.Num()));
                bSame = false;
                continue;
            }
            int32 Diff = 0;
            int32 First = INDEX_NONE;
            for (int32 i = 0; i < Px.Num(); ++i)
            {
                if (Px[i] != W.Pixels[i]) { First = First == INDEX_NONE ? i : First; ++Diff; }
            }
            if (Diff > 0)
            {
                T.AddError(FString::Printf(TEXT("[%s] record %d (%s): %d pixels differ; first at %d: %s, want %s"), *Case, r,
                    *W.Channel, Diff, First, *Px[First].ToString(), *W.Pixels[First].ToString()));
                bSame = false;
            }
        }
        if (Got.Visualization.IsValid() != Want.bVisualization)
        {
            T.AddError(FString::Printf(TEXT("[%s] live view %s, the reference %s"), *Case,
                Got.Visualization.IsValid() ? TEXT("made") : TEXT("not made"), Want.bVisualization ? TEXT("makes it") : TEXT("does not")));
            bSame = false;
        }
        else if (Want.bVisualization && Got.Visualization->GetLdr() != Want.Visualization)
        {
            T.AddError(FString::Printf(TEXT("[%s] the live view's pixels differ from the reference's"), *Case));
            bSame = false;
        }
        return bSame;
    }

    // ---- Stimuli ----

    /** Width x Height pixels of RGBA16f, each channel's bit pattern given. */
    FSensorReadbackFrame Hdr16Frame(int32 Width, int32 Height, TFunctionRef<void(int32 i, uint16 (&Rgba)[4])> Pixel)
    {
        FSensorReadbackFrame Frame;
        Frame.Format = ESensorReadbackFormat::Hdr16f;
        Frame.Width = Width;
        Frame.Height = Height;
        Frame.Bytes.SetNumUninitialized(Width * Height * static_cast<int32>(sizeof(FFloat16Color)));
        for (int32 i = 0; i < Width * Height; ++i)
        {
            uint16 Rgba[4] = { 0, 0, 0, 0x3C00 };
            Pixel(i, Rgba);
            FMemory::Memcpy(Frame.Bytes.GetData() + i * sizeof(FFloat16Color), Rgba, sizeof(Rgba));
        }
        return Frame;
    }

    /** Width x Height pixels of RGBA32f. */
    FSensorReadbackFrame Hdr32Frame(int32 Width, int32 Height, TFunctionRef<FLinearColor(int32 i)> Pixel)
    {
        FSensorReadbackFrame Frame;
        Frame.Format = ESensorReadbackFormat::Hdr32f;
        Frame.Width = Width;
        Frame.Height = Height;
        Frame.Bytes.SetNumUninitialized(Width * Height * static_cast<int32>(sizeof(FLinearColor)));
        for (int32 i = 0; i < Width * Height; ++i)
        {
            const FLinearColor C = Pixel(i);
            FMemory::Memcpy(Frame.Bytes.GetData() + i * sizeof(FLinearColor), &C, sizeof(C));
        }
        return Frame;
    }

    float FromBits(uint32 Bits)
    {
        float F;
        FMemory::Memcpy(&F, &Bits, sizeof(F));
        return F;
    }

    /** Floats a few ULP either side of every k/255 and (k + 0.5)/255, and the odd values. */
    TArray<float> EdgeFloats()
    {
        TArray<float> Out;
        for (int32 k = 0; k < 256; ++k)
        {
            for (const float Base : { static_cast<float>(k) / 255.0f, (static_cast<float>(k) + 0.5f) / 255.0f })
            {
                float Down = Base;
                float Up = Base;
                Out.Add(Base);
                for (int32 Step = 0; Step < 4; ++Step)
                {
                    Down = std::nextafter(Down, -std::numeric_limits<float>::infinity());
                    Up = std::nextafter(Up, std::numeric_limits<float>::infinity());
                    Out.Add(Down);
                    Out.Add(Up);
                }
            }
        }
        const float Odd[] = { 0.0f, -0.0f, -1e-30f, -0.001f, -0.5f, -1.0f, -std::numeric_limits<float>::max(), 1.0001f, 2.0f,
            1e30f, std::numeric_limits<float>::max(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
            std::numeric_limits<float>::quiet_NaN(), FromBits(0x7F800001u) /* signalling NaN */, FromBits(0xFFC00000u) /* negative NaN */,
            FromBits(0x7FFFFFFFu), std::numeric_limits<float>::denorm_min(), 1e-40f };
        for (const float V : Odd) { Out.Add(V); }
        return Out;
    }

    /** The tables the frames are decoded with: remapped classes, class-0 stencils, instances, a distinct colour per
     *  class. */
    FSegFrameTables MakeTables(bool bIdentity)
    {
        FSegFrameTables T;
        for (int32 s = 0; s < 256; ++s)
        {
            T.ClassOfStencil[s] = static_cast<uint8>(s);
            T.ClassColor[s] = FColor(static_cast<uint8>(s), static_cast<uint8>((s * 37 + 11) & 0xFF), static_cast<uint8>(255 - s), 255);
        }
        if (bIdentity)
        {
            return T;
        }
        T.ClassOfStencil[50] = 7;
        T.ClassOfStencil[51] = 7;
        T.ClassOfStencil[200] = 3;
        T.ClassOfStencil[210] = 0;   // a thermal-only mesh: class 0
        T.ClassOfStencil[77] = 0;
        T.ClassOfStencil[120] = 9;
        return T;
    }

    /** Instance tables of a world with numbers up to 65,279 (RS ADR-0052): a class per number, every seventh number
     *  with none (a number no live mesh holds), so a frame's numbers hit classes, unlabelled entries and, past the
     *  end, numbers with no entry.
     *  @param Size  The table's size (numbers 0 .. Size - 1). */
    TSharedPtr<const FRsInstanceTables> MakeInstanceTables(int32 Size, int32 Draws)
    {
        TSharedRef<FRsInstanceTables> T = MakeShared<FRsInstanceTables>();
        T->Draws = Draws;
        T->ClassOfInstance.SetNumZeroed(Size);
        for (int32 n = 1; n < Size; ++n)
        {
            T->ClassOfInstance[n] = n % 7 == 0 ? 0 : static_cast<uint8>((n * 37 + 3) & 0xFF);
        }
        return T;
    }

    FSemanticOutputConfig Output(const TCHAR* Subfolder, ESemanticOutputType Type, bool bEnabled = true)
    {
        return FSemanticOutputConfig(bEnabled, Subfolder, Type);
    }

    /** A simple hash: the stimuli's "random" bit patterns. */
    uint32 Mix(uint32 X)
    {
        X ^= X >> 16; X *= 0x7FEB352Du; X ^= X >> 15; X *= 0x846CA68Bu; X ^= X >> 16;
        return X;
    }
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegInPlaceEveryHalfTest,
    "RealisticSensors.Segmentation.InPlace.EveryHalfBitPattern", TestFlags)

bool FRSSegInPlaceEveryHalfTest::RunTest(const FString& Parameters)
{
    FSegCapturedFrame Captured;
    Captured.Tables = MakeTables(/*bIdentity*/ true);   // class id = stencil: the class-id image shows the stencil
    Captured.Settings.Outputs = { Output(TEXT("raw"), ESemanticOutputType::ClassID) };
    const FSensorReadbackFrame ClassPass = Hdr16Frame(256, 256, [](int32 i, uint16 (&Rgba)[4])
    {
        Rgba[0] = static_cast<uint16>(i);
        Rgba[1] = static_cast<uint16>(Mix(i));
        Rgba[2] = static_cast<uint16>(Mix(i) >> 16);
    });
    const FCameraFrameOutput Got = FRSSegInPlaceTestAccess::Compute(Captured, false, FIntPoint(256, 256), ClassPass, nullptr);
    const FRefOutput Want = RefCompute(Captured, false, ClassPass, nullptr);
    TestEqual(TEXT("precondition: the reference makes the class-id image"), Want.Records.Num(), 1);

    // Each bit pattern's stencil named, for a failure's line.
    if (Got.Records.Num() == 1 && Want.Records.Num() == 1 && Got.Records[0].Payload->GetLdr().Num() == 65536)
    {
        int32 Wrong = 0;
        const FFloat16Color* Halves = reinterpret_cast<const FFloat16Color*>(ClassPass.Bytes.GetData());
        for (int32 i = 0; i < 65536; ++i)
        {
            const uint8 WantStencil = RefDecode8(FLinearColor(Halves[i]).R);
            const uint8 GotStencil = Got.Records[0].Payload->GetLdr()[i].R;
            if (GotStencil != WantStencil && ++Wrong <= 8)
            {
                AddError(FString::Printf(TEXT("half 0x%04x: stencil %d, the reference %d"), i, GotStencil, WantStencil));
            }
        }
        TestEqual(TEXT("bit patterns whose stencil differs from the reference's"), Wrong, 0);
    }
    SameAsReference(*this, TEXT("every half bit pattern"), Got, Want);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegInPlaceHdr32fEdgesTest,
    "RealisticSensors.Segmentation.InPlace.Hdr32fRoundingEdges", TestFlags)

bool FRSSegInPlaceHdr32fEdgesTest::RunTest(const FString& Parameters)
{
    const TArray<float> Edges = EdgeFloats();
    FSegCapturedFrame Captured;
    Captured.Tables = MakeTables(/*bIdentity*/ true);
    Captured.Settings.Outputs = { Output(TEXT("raw"), ESemanticOutputType::ClassID) };
    const FSensorReadbackFrame ClassPass = Hdr32Frame(Edges.Num(), 1, [&Edges](int32 i)
    {
        return FLinearColor(Edges[i], 0.25f, 0.5f, 1.0f);
    });
    const FCameraFrameOutput Got = FRSSegInPlaceTestAccess::Compute(Captured, false, FIntPoint(Edges.Num(), 1), ClassPass, nullptr);
    const FRefOutput Want = RefCompute(Captured, false, ClassPass, nullptr);
    TestEqual(TEXT("precondition: the reference makes the class-id image"), Want.Records.Num(), 1);
    if (Got.Records.Num() == 1 && Got.Records[0].Payload->GetLdr().Num() == Edges.Num())
    {
        int32 Wrong = 0;
        for (int32 i = 0; i < Edges.Num(); ++i)
        {
            const uint8 WantStencil = RefDecode8(Edges[i]);
            const uint8 GotStencil = Got.Records[0].Payload->GetLdr()[i].R;
            if (GotStencil != WantStencil && ++Wrong <= 8)
            {
                uint32 Bits;
                FMemory::Memcpy(&Bits, &Edges[i], sizeof(Bits));
                AddError(FString::Printf(TEXT("float %.9g (0x%08x): stencil %d, the reference %d"), Edges[i], Bits, GotStencil, WantStencil));
            }
        }
        TestEqual(TEXT("floats whose stencil differs from the reference's"), Wrong, 0);
    }
    SameAsReference(*this, TEXT("Hdr32f rounding edges"), Got, Want);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegInPlaceWholeFrameTest,
    "RealisticSensors.Segmentation.InPlace.WholeFrameMatchesOldComputation", TestFlags)

bool FRSSegInPlaceWholeFrameTest::RunTest(const FString& Parameters)
{
    const TArray<float> Edges = EdgeFloats();
    const FIntPoint Rasters[] = { FIntPoint(16, 16), FIntPoint(131, 129) };
    enum class EColorized { Off, Output, LiveViewOnly, Both };
    // Stencil draws (RS ADR-0052): twice with an RGBA16f or an RGBA32f second picture, or once (no second picture).
    enum class EInstance { Off, Twice16, Twice32, Once, ListedButOff };
    int32 Cases = 0;
    int32 Failed = 0;

    for (const FIntPoint Raster : Rasters)
    {
        const int32 N = Raster.X * Raster.Y;
        // Every stencil 0..255 in the class pass (pixel i holds stencil i % 256 as the material writes it), and past
        // the first 256 pixels, at every third one, a hashed bit pattern / an edge float instead.
        const FSensorReadbackFrame Class16 = Hdr16Frame(Raster.X, Raster.Y, [](int32 i, uint16 (&Rgba)[4])
        {
            Rgba[0] = i >= 256 && i % 3 == 2 ? static_cast<uint16>(Mix(i)) : FFloat16(static_cast<float>(i % 256) / 255.0f).Encoded;
            Rgba[1] = static_cast<uint16>(Mix(i + 1));
        });
        const FSensorReadbackFrame Class32 = Hdr32Frame(Raster.X, Raster.Y, [&Edges](int32 i)
        {
            const float R = i >= 256 && i % 3 == 2 ? Edges[(i * 13) % Edges.Num()] : static_cast<float>(i % 256) / 255.0f;
            return FLinearColor(R, 0.5f, 0.25f, 1.0f);
        });
        // The instance pass: its three channels over the same edges (RGBA32f) or hashed bit patterns (RGBA16f).
        const FSensorReadbackFrame Inst16 = Hdr16Frame(Raster.X, Raster.Y, [](int32 i, uint16 (&Rgba)[4])
        {
            const uint32 H = Mix(i * 3 + 17);
            Rgba[0] = static_cast<uint16>(H);
            Rgba[1] = static_cast<uint16>(H >> 16);
            Rgba[2] = i % 2 ? static_cast<uint16>(Mix(H)) : FFloat16((static_cast<float>(i % 256) + 0.5f) / 255.0f).Encoded;
        });
        const FSensorReadbackFrame Inst32 = Hdr32Frame(Raster.X, Raster.Y, [&Edges](int32 i)
        {
            return FLinearColor(Edges[i % Edges.Num()], Edges[(i * 3 + 1) % Edges.Num()], Edges[(i * 7 + 2) % Edges.Num()], 1.0f);
        });

        for (const FSensorReadbackFrame* ClassPass : { &Class16, &Class32 })
        {
            for (const EColorized Colorized : { EColorized::Off, EColorized::Output, EColorized::LiveViewOnly, EColorized::Both })
            {
                for (const bool bClassId : { false, true })
                {
                    for (const EInstance Instance : { EInstance::Off, EInstance::Twice16, EInstance::Twice32, EInstance::Once,
                        EInstance::ListedButOff })
                    {
                        FSegCapturedFrame Captured;
                        Captured.Tables = MakeTables(/*bIdentity*/ false);
                        TArray<FSemanticOutputConfig>& Outputs = Captured.Settings.Outputs;
                        Outputs.Add(Output(TEXT("disabled"), ESemanticOutputType::ClassID, /*bEnabled*/ false));
                        if (bClassId) { Outputs.Add(Output(TEXT("raw"), ESemanticOutputType::ClassID)); }
                        if (Instance != EInstance::Off) { Outputs.Add(Output(TEXT("raw_instance"), ESemanticOutputType::InstanceID)); }
                        if (Colorized == EColorized::Output || Colorized == EColorized::Both)
                        {
                            Outputs.Add(Output(TEXT("raw_colorized"), ESemanticOutputType::Colorized));
                        }
                        if (bClassId) { Outputs.Add(Output(TEXT("raw_again"), ESemanticOutputType::ClassID)); }   // one payload
                        Captured.Settings.bEnableInstanceOutput = Instance != EInstance::Off && Instance != EInstance::ListedButOff;
                        Captured.Settings.InstanceDraws = Instance == EInstance::Once ? 1
                            : (Instance == EInstance::Twice16 || Instance == EInstance::Twice32) ? 2 : 0;
                        if (Captured.Settings.InstanceDraws > 0)
                        {
                            Captured.Tables.InstanceTables = MakeInstanceTables(RS::Labels::MaxInstanceNumber + 1,
                                Captured.Settings.InstanceDraws);
                        }
                        const bool bVisualize = Colorized == EColorized::LiveViewOnly || Colorized == EColorized::Both;
                        const FSensorReadbackFrame* InstancePass = Instance == EInstance::Twice16 ? &Inst16
                            : Instance == EInstance::Twice32 ? &Inst32 : nullptr;

                        const FString Case = FString::Printf(TEXT("%dx%d, class %s, colorized %d, class id %d, instance %d"),
                            Raster.X, Raster.Y, ClassPass == &Class16 ? TEXT("16f") : TEXT("32f"), static_cast<int32>(Colorized),
                            bClassId ? 1 : 0, static_cast<int32>(Instance));
                        const FCameraFrameOutput Got = FRSSegInPlaceTestAccess::Compute(Captured, bVisualize, Raster, *ClassPass, InstancePass);
                        const FRefOutput Want = RefCompute(Captured, bVisualize, *ClassPass, InstancePass);
                        ++Cases;
                        Failed += SameAsReference(*this, Case, Got, Want) ? 0 : 1;
                        if (Instance != EInstance::Off && Instance != EInstance::ListedButOff)
                        {
                            TestTrue(FString::Printf(TEXT("[%s] precondition: the reference makes an instance image"), *Case),
                                Want.Records.ContainsByPredicate([](const FRefRecord& R) { return R.Channel == TEXT("raw_instance"); }));
                        }
                        if (Got.Visualization.IsValid())
                        {
                            const FCameraFrameRecord* ColorRec = Got.Records.FindByPredicate([](const FCameraFrameRecord& R)
                                { return R.Channel == TEXT("raw_colorized"); });
                            TestTrue(FString::Printf(TEXT("[%s] the live view shares the colorized output's payload"), *Case),
                                !ColorRec || Got.Visualization.Get() == &ColorRec->Payload.Get());
                        }
                    }
                }
            }
        }
        // The stimulus holds every stencil, and the tables mask some: the cases above see all of it.
        TArray<FLinearColor> Widened;
        RefWiden(Class16, Widened);
        TSet<uint8> Seen;
        for (const FLinearColor& C : Widened) { Seen.Add(RefDecode8(C.R)); }
        TestEqual(FString::Printf(TEXT("precondition (%dx%d): the class pass holds all 256 stencils"), Raster.X, Raster.Y), Seen.Num(), 256);
    }
    TestEqual(TEXT("cases that differ from the reference"), Failed, 0);
    TestEqual(TEXT("cases run"), Cases, 2 * 2 * 4 * 2 * 5);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegInPlaceUnderPoisonTest,
    "RealisticSensors.Segmentation.InPlace.UnderPoisonedRecycler", TestFlags)

bool FRSSegInPlaceUnderPoisonTest::RunTest(const FString& Parameters)
{
    const TArray<float> Edges = EdgeFloats();
    const FIntPoint Raster(512, 512);
    const int32 N = Raster.X * Raster.Y;
    static_assert(512 * 512 >= RS::RecycledArrays::MinKeptBytes, "the stencil array must be big enough to be kept");
    enum class EColorized { Off, Output, LiveViewOnly, Both };
    enum class EInstance { Off, Twice16, Twice32 };   // stencil draws, twice (RS ADR-0052)

    const FSensorReadbackFrame Class16 = Hdr16Frame(Raster.X, Raster.Y, [](int32 i, uint16 (&Rgba)[4])
    {
        Rgba[0] = i >= 256 && i % 3 == 2 ? static_cast<uint16>(Mix(i)) : FFloat16(static_cast<float>(i % 256) / 255.0f).Encoded;
        Rgba[1] = static_cast<uint16>(Mix(i + 1));
    });
    const FSensorReadbackFrame Class32 = Hdr32Frame(Raster.X, Raster.Y, [&Edges](int32 i)
    {
        const float R = i >= 256 && i % 3 == 2 ? Edges[(i * 13) % Edges.Num()] : static_cast<float>(i % 256) / 255.0f;
        return FLinearColor(R, 0.5f, 0.25f, 1.0f);
    });
    const FSensorReadbackFrame Inst16 = Hdr16Frame(Raster.X, Raster.Y, [](int32 i, uint16 (&Rgba)[4])
    {
        const uint32 H = Mix(i * 3 + 17);
        Rgba[0] = static_cast<uint16>(H);
        Rgba[1] = static_cast<uint16>(H >> 16);
        Rgba[2] = i % 2 ? static_cast<uint16>(Mix(H)) : FFloat16((static_cast<float>(i % 256) + 0.5f) / 255.0f).Encoded;
    });
    const FSensorReadbackFrame Inst32 = Hdr32Frame(Raster.X, Raster.Y, [&Edges](int32 i)
    {
        return FLinearColor(Edges[i % Edges.Num()], Edges[(i * 3 + 1) % Edges.Num()], Edges[(i * 7 + 2) % Edges.Num()], 1.0f);
    });

    int32 Cases = 0;
    int32 Failed = 0;
    int64 Reused = 0;
    for (const FSensorReadbackFrame* ClassPass : { &Class16, &Class32 })
    {
        for (const EColorized Colorized : { EColorized::Off, EColorized::Output, EColorized::LiveViewOnly, EColorized::Both })
        {
            for (const bool bClassId : { false, true })
            {
                for (const EInstance Instance : { EInstance::Off, EInstance::Twice16, EInstance::Twice32 })
                {
                    FSegCapturedFrame Captured;
                    Captured.Tables = MakeTables(/*bIdentity*/ false);
                    TArray<FSemanticOutputConfig>& Outputs = Captured.Settings.Outputs;
                    if (bClassId) { Outputs.Add(Output(TEXT("raw"), ESemanticOutputType::ClassID)); }
                    if (Instance != EInstance::Off) { Outputs.Add(Output(TEXT("raw_instance"), ESemanticOutputType::InstanceID)); }
                    if (Colorized == EColorized::Output || Colorized == EColorized::Both)
                    {
                        Outputs.Add(Output(TEXT("raw_colorized"), ESemanticOutputType::Colorized));
                    }
                    Captured.Settings.bEnableInstanceOutput = Instance != EInstance::Off;
                    Captured.Settings.InstanceDraws = Captured.Settings.bEnableInstanceOutput ? 2 : 0;
                    if (Captured.Settings.InstanceDraws > 0)
                    {
                        Captured.Tables.InstanceTables = MakeInstanceTables(RS::Labels::MaxInstanceNumber + 1, 2);
                    }
                    const bool bVisualize = Colorized == EColorized::LiveViewOnly || Colorized == EColorized::Both;
                    const FSensorReadbackFrame* InstancePass = Instance == EInstance::Twice16 ? &Inst16
                        : Instance == EInstance::Twice32 ? &Inst32 : nullptr;
                    const FString Case = FString::Printf(TEXT("class %s, colorized %d, class id %d, instance %d"),
                        ClassPass == &Class16 ? TEXT("16f") : TEXT("32f"), static_cast<int32>(Colorized), bClassId ? 1 : 0,
                        static_cast<int32>(Instance));
                    const FRefOutput Want = RefCompute(Captured, bVisualize, *ClassPass, InstancePass);
                    ++Cases;
                    {
                        RealisticSensorsTests::FScopedRecycler Empty;
                        const FCameraFrameOutput Got = FRSSegInPlaceTestAccess::Compute(Captured, bVisualize, Raster, *ClassPass, InstancePass);
                        Failed += SameAsReference(*this, Case + TEXT(", recycler empty"), Got, Want) ? 0 : 1;
                    }
                    {
                        RealisticSensorsTests::FScopedRecycler Poisoned(/*bPoison*/ true);
                        if (!TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays exists"), Poisoned.bPoisonFound)) { return false; }
                        RealisticSensorsTests::PreloadRecycler<FColor>(N, 4);   // every image
                        RealisticSensorsTests::PreloadRecycler<uint8>(N, 2);    // byte arrays (no image of this frame takes one)
                        const FCameraFrameOutput Got = FRSSegInPlaceTestAccess::Compute(Captured, bVisualize, Raster, *ClassPass, InstancePass);
                        const int64 CaseReused = RS::RecycledArrays::GetStats().TakesReused;
                        Failed += SameAsReference(*this, Case + TEXT(", recycler poisoned"), Got, Want) ? 0 : 1;
                        if ((Want.Records.Num() > 0 || Want.bVisualization) && CaseReused == 0)
                        {
                            AddError(FString::Printf(TEXT("[%s] the frame made images and took no recycled array: vacuous"), *Case));
                        }
                        Reused += CaseReused;
                    }
                }
            }
        }
    }
    TestEqual(TEXT("cases that differ from the reference"), Failed, 0);
    TestEqual(TEXT("cases run"), Cases, 2 * 4 * 2 * 3);
    TestTrue(TEXT("recycled arrays were taken"), Reused > 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegInPlaceRefusedInputsTest,
    "RealisticSensors.Segmentation.InPlace.RefusedInputs", TestFlags)

bool FRSSegInPlaceRefusedInputsTest::RunTest(const FString& Parameters)
{
    FSegCapturedFrame Captured;
    Captured.Tables = MakeTables(/*bIdentity*/ false);
    Captured.Settings.Outputs = { Output(TEXT("raw"), ESemanticOutputType::ClassID), Output(TEXT("raw_instance"), ESemanticOutputType::InstanceID),
        Output(TEXT("raw_colorized"), ESemanticOutputType::Colorized) };
    Captured.Settings.bEnableInstanceOutput = true;
    Captured.Settings.InstanceDraws = 2;   // stencil draws, twice (RS ADR-0052)
    Captured.Tables.InstanceTables = MakeInstanceTables(1024, 2);
    auto Stencils = [](int32 i, uint16 (&Rgba)[4]) { Rgba[0] = FFloat16(static_cast<float>(i % 256) / 255.0f).Encoded; };
    const FSensorReadbackFrame Good = Hdr16Frame(8, 4, Stencils);
    const FSensorReadbackFrame GoodInstance = Hdr16Frame(8, 4, [](int32 i, uint16 (&Rgba)[4]) { Rgba[0] = FFloat16(static_cast<float>(i % 3) / 255.0f).Encoded; });

    struct FRefusedCase
    {
        const TCHAR* Name;
        FSensorReadbackFrame Frame;
    };
    TArray<FRefusedCase> Refused;
    Refused.Add({ TEXT("0x0"), Hdr16Frame(0, 0, Stencils) });
    {
        FRefusedCase& C = Refused.Add_GetRef({ TEXT("Hdr16f, a byte too few"), Good });
        C.Frame.Bytes.Pop();
    }
    {
        FRefusedCase& C = Refused.Add_GetRef({ TEXT("Hdr16f, a pixel too many"), Good });
        C.Frame.Bytes.AddZeroed(sizeof(FFloat16Color));
    }
    {
        FRefusedCase& C = Refused.Add_GetRef({ TEXT("Hdr32f with Hdr16f's byte count"), Good });
        C.Frame.Format = ESensorReadbackFormat::Hdr32f;
    }
    {
        FRefusedCase& C = Refused.Add_GetRef({ TEXT("Ldr8"), Good });
        C.Frame.Format = ESensorReadbackFormat::Ldr8;
        C.Frame.Bytes.SetNum(8 * 4 * sizeof(FColor));
    }

    // The class pass refused, for both decodes: drawn twice with its good second picture given (the lookup's own
    // check of the class pass is what refuses it), and drawn at rest (the stencil decode's).
    FSegCapturedFrame AtRest = Captured;
    AtRest.Settings.InstanceDraws = 0;
    AtRest.Tables.InstanceTables.Reset();
    for (const FRefusedCase& C : Refused)
    {
        for (const FSegCapturedFrame* Frame : { &Captured, &AtRest })
        {
            for (const bool bVisualize : { false, true })
            {
                const FString Case = FString::Printf(TEXT("class pass %s, draws %d, live view %d"), C.Name,
                    Frame->Settings.InstanceDraws, bVisualize ? 1 : 0);
                const FSensorReadbackFrame* Second = Frame->Settings.InstanceDraws == 2 ? &GoodInstance : nullptr;
                const FCameraFrameOutput Got = FRSSegInPlaceTestAccess::Compute(*Frame, bVisualize,
                    FIntPoint(C.Frame.Width, C.Frame.Height), C.Frame, Second);
                const FRefOutput Want = RefCompute(*Frame, bVisualize, C.Frame, Second);
                TestTrue(FString::Printf(TEXT("[%s] precondition: the reference makes nothing"), *Case), Want.Records.Num() == 0 && !Want.bVisualization);
                TestTrue(FString::Printf(TEXT("[%s] nothing made"), *Case), Got.Records.Num() == 0 && !Got.Visualization.IsValid());
                SameAsReference(*this, Case, Got, Want);
            }
        }
    }
    // ...and the good class pass makes images in both (the checks above are not vacuous).
    for (const FSegCapturedFrame* Frame : { &Captured, &AtRest })
    {
        const FSensorReadbackFrame* Second = Frame->Settings.InstanceDraws == 2 ? &GoodInstance : nullptr;
        const FCameraFrameOutput Got = FRSSegInPlaceTestAccess::Compute(*Frame, true, FIntPoint(8, 4), Good, Second);
        TestTrue(FString::Printf(TEXT("[a good class pass, draws %d] images made"), Frame->Settings.InstanceDraws), Got.Records.Num() > 0);
        SameAsReference(*this, FString::Printf(TEXT("a good class pass, draws %d"), Frame->Settings.InstanceDraws), Got,
            RefCompute(*Frame, true, Good, Second));
    }

    // A refused second picture (wrong size, wrong format, or 0x0 beside an 8x4 class pass): no class can be read from
    // half a number, so nothing is made (RS ADR-0052; the gather refuses such a frame before this).
    for (const FRefusedCase& C : Refused)
    {
        const FString Case = FString::Printf(TEXT("second picture %s"), C.Name);
        const FCameraFrameOutput Got = FRSSegInPlaceTestAccess::Compute(Captured, true, FIntPoint(8, 4), Good, &C.Frame);
        const FRefOutput Want = RefCompute(Captured, true, Good, &C.Frame);
        TestTrue(FString::Printf(TEXT("[%s] precondition: the reference makes nothing"), *Case), Want.Records.Num() == 0 && !Want.bVisualization);
        TestTrue(FString::Printf(TEXT("[%s] nothing made"), *Case), Got.Records.Num() == 0 && !Got.Visualization.IsValid());
        SameAsReference(*this, Case, Got, Want);
    }
    // ...and the good second picture beside it makes every image (the check above is not vacuous).
    {
        const FCameraFrameOutput Got = FRSSegInPlaceTestAccess::Compute(Captured, true, FIntPoint(8, 4), Good, &GoodInstance);
        const FRefOutput Want = RefCompute(Captured, true, Good, &GoodInstance);
        TestEqual(TEXT("[a good second picture] the reference makes the three images"), Want.Records.Num(), 3);
        SameAsReference(*this, TEXT("a good second picture"), Got, Want);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
