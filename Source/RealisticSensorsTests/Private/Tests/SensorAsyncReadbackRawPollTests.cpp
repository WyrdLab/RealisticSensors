// The readback's raw poll (FSensorAsyncReadback::PollRawForFrame) and its conversions (ConvertToColor /
// ConvertToLinear): a sensor on the frame worker polls on the game thread and converts on a pool thread (testbed perf
// 3d, step 5, task A), where the converting polls (PollResultForFrame / PollResultForFrameHDR) did both on the game
// thread.
//
// PURPOSE
// The pixels must not change: the converting polls ARE the raw poll followed by the conversion, one code path, and the
// raw poll hands the landed buffer over instead of copying it.
//
//   AsyncReadback.RawPoll.SameAsConvertingPoll
//       For each readback format (Ldr8: RGB's LDR target; Hdr16f: RGB's HDR target and segmentation's two passes;
//       Hdr32f: the DVS's), unpadded and with padded staging rows (a 61-pixel row in a 256-byte-aligned pitch): the
//       staging rows go through DePitchRows as the copy task does, and the same bytes land in two queues. One is
//       polled by the converting poll, the other by the raw poll then the conversion: the same verdict and timing,
//       and the same pixels byte for byte; and both equal a serial conversion written out here (memcpy for Ldr8 and
//       Hdr32f, FLinearColor(FFloat16Color) per pixel for Hdr16f, the half patterns including zeros, subnormals,
//       infinities and NaNs). Then an Hdr16f frame of two chunks (256x128) converted inside a frame's computing on
//       the frame worker's pool thread while the game thread waits in Flush: the same pixels, and no deadlock.
//   AsyncReadback.RawPoll.HandsTheBufferOver
//       The raw poll's bytes are the landed buffer itself (the same allocation): the game thread copies no pixel.
//   AsyncReadback.RawPoll.VerdictsAsConvertingPoll
//       Pending (nothing landed), Missed (a newer frame landed, the target never will), and a payload of the wrong
//       size (both polls Missed and consume it, the converting poll empties its pixels, the raw poll leaves its frame
//       as it was). A conversion refuses the other kind's frame (emptied, false).
//   AsyncReadback.RawPoll.UnderPoisonedRecycler
//       Each format at 256x256 (every converted array big enough to be recycled), with the recycler holding arrays
//       of those sizes filled with the poison byte (rs.Debug.PoisonRecycledArrays): the conversions of a raw-polled
//       frame and the converting polls give the serial conversion's pixels, byte for byte, and took recycled arrays
//       (else it proves nothing).
//
// WHAT IS DRIVEN
// The real queue's poll path (seek, dequeue, size check, conversion). The seam is FSensorAsyncReadback::
// AddLandedFrameForTest: under -nullrhi no copy ever lands, so the test lands a frame's bytes as the copy task leaves
// them. The copy task's own de-pitch is the real DePitchRows.
//
// MUTATION THIS MUST FAIL: a conversion that is not the converting poll's (a different widen, a copy of the wrong
// stride): SameAsConvertingPoll red. A raw poll that copies the payload: HandsTheBufferOver red.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.AsyncReadback.RawPoll;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorFrameWorker.h"
#include "HAL/PlatformTLS.h"
#include "Math/Float16Color.h"
#include "../TestRecycledArrays.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    const TCHAR* FormatName(ESensorReadbackFormat Format)
    {
        return Format == ESensorReadbackFormat::Ldr8 ? TEXT("Ldr8") : Format == ESensorReadbackFormat::Hdr16f ? TEXT("Hdr16f") : TEXT("Hdr32f");
    }

    /** The half patterns an RGBA16f target can hold, besides ordinary values: +-0, the smallest subnormal, the
     *  largest normal, +-Inf, a quiet NaN. */
    const uint16 SpecialHalves[] = { 0x0000, 0x8000, 0x0001, 0x7BFF, 0x7C00, 0xFC00, 0x7E00, 0x3C00, 0x3555 };

    /** Width x Height pixels of Format in staging rows of PitchBytes (padding 0xEE): every pixel byte a function of
     *  its place, the half patterns of SpecialHalves spread through an Hdr16f image, an Hdr32f image ordinary floats. */
    TArray<uint8> MakeStagingRows(ESensorReadbackFormat Format, int32 Width, int32 Height, int32 PitchBytes)
    {
        const int32 Bpp = FSensorAsyncReadback::GetBytesPerPixel(Format);
        TArray<uint8> Rows;
        Rows.Init(0xEE, PitchBytes * Height);
        for (int32 Y = 0; Y < Height; ++Y)
        {
            uint8* Row = Rows.GetData() + Y * PitchBytes;
            for (int32 X = 0; X < Width; ++X)
            {
                const int32 i = Y * Width + X;
                uint8* Px = Row + X * Bpp;
                if (Format == ESensorReadbackFormat::Ldr8)
                {
                    for (int32 c = 0; c < 4; ++c) { Px[c] = static_cast<uint8>((i * 7 + c * 61) & 0xFF); }
                }
                else if (Format == ESensorReadbackFormat::Hdr16f)
                {
                    uint16* H = reinterpret_cast<uint16*>(Px);
                    for (int32 c = 0; c < 4; ++c)
                    {
                        const int32 k = i * 4 + c;
                        H[c] = (k % 5 == 0) ? SpecialHalves[(k / 5) % UE_ARRAY_COUNT(SpecialHalves)]
                                            : static_cast<uint16>((k * 2654435761u) >> 17);
                    }
                }
                else
                {
                    float* F = reinterpret_cast<float*>(Px);
                    for (int32 c = 0; c < 4; ++c) { F[c] = -3.0f + 0.0137f * static_cast<float>(i * 4 + c); }
                }
            }
        }
        return Rows;
    }

    /** The tight bytes the copy task leaves (its DePitchRows), from staging rows of PitchBytes. */
    TArray<uint8> CopyTaskBytes(const TArray<uint8>& Rows, ESensorReadbackFormat Format, int32 Width, int32 Height, int32 PitchBytes)
    {
        const int32 Stride = Width * FSensorAsyncReadback::GetBytesPerPixel(Format);
        TArray<uint8> Tight;
        Tight.SetNumUninitialized(Stride * Height);
        verify(FSensorAsyncReadback::DePitchRows(Rows.GetData(), PitchBytes, Stride, Height, Tight.GetData()));
        return Tight;
    }

    FSensorTimingInfo LandedTiming(int64 Frame)
    {
        return FSensorTimingInfo::AtCapture(Frame, 2.0 + 0.1 * Frame, 1000000000 + 100000000 * Frame);
    }

    bool SameTiming(const FSensorTimingInfo& A, const FSensorTimingInfo& B)
    {
        return A.FrameNumber == B.FrameNumber && A.CaptureStartNs == B.CaptureStartNs && A.CaptureEndNs == B.CaptureEndNs;
    }

    template <typename PixelType>
    bool SameBytes(const TArray<PixelType>& A, const TArray<PixelType>& B)
    {
        return A.Num() == B.Num() && FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(PixelType)) == 0;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRawPollSameAsConvertingTest,
    "RealisticSensors.AsyncReadback.RawPoll.SameAsConvertingPoll", TestFlags)

bool FRSRawPollSameAsConvertingTest::RunTest(const FString& Parameters)
{
    constexpr int32 Width = 61;    // a 61-pixel row is never a multiple of a 256-byte pitch
    constexpr int32 Height = 7;
    const ESensorReadbackFormat Formats[] = { ESensorReadbackFormat::Ldr8, ESensorReadbackFormat::Hdr16f, ESensorReadbackFormat::Hdr32f };
    for (const ESensorReadbackFormat Format : Formats)
    {
        const int32 Stride = Width * FSensorAsyncReadback::GetBytesPerPixel(Format);
        const int32 Pitches[] = { Stride, Align(Stride, 256) };
        for (const int32 Pitch : Pitches)
        {
            const FString Case = FString::Printf(TEXT("[%s, pitch %d for a %d-byte row]"), FormatName(Format), Pitch, Stride);
            if (Pitch != Stride && !TestTrue(FString::Printf(TEXT("%s precondition: the rows are padded"), *Case), Pitch > Stride)) { continue; }
            const TArray<uint8> Rows = MakeStagingRows(Format, Width, Height, Pitch);
            const TArray<uint8> Tight = CopyTaskBytes(Rows, Format, Width, Height, Pitch);

            FSensorAsyncReadback Converting;
            FSensorAsyncReadback Raw;
            if (!TestTrue(FString::Printf(TEXT("%s precondition: both queues initialize"), *Case),
                Converting.Initialize(Width, Height, Format) && Raw.Initialize(Width, Height, Format))) { continue; }
            Converting.AddLandedFrameForTest(LandedTiming(5), TArray<uint8>(Tight));
            Raw.AddLandedFrameForTest(LandedTiming(5), TArray<uint8>(Tight));

            FSensorTimingInfo ConvertingTiming, RawTiming;
            FSensorReadbackFrame RawFrame;
            const FSensorAsyncReadback::EFramePollVerdict RawVerdict = Raw.PollRawForFrame(5, RawFrame, RawTiming);
            TestTrue(FString::Printf(TEXT("%s the raw poll matched"), *Case), RawVerdict == FSensorAsyncReadback::EFramePollVerdict::Matched);
            TestTrue(FString::Printf(TEXT("%s ...with the queue's format and raster"), *Case),
                RawFrame.Format == Format && RawFrame.Width == Width && RawFrame.Height == Height);
            TestTrue(FString::Printf(TEXT("%s ...and the bytes the copy task left"), *Case), RawFrame.Bytes == Tight);

            if (Format == ESensorReadbackFormat::Ldr8)
            {
                TArray<FColor> Polled, Converted;
                const FSensorAsyncReadback::EFramePollVerdict V = Converting.PollResultForFrame(5, Polled, ConvertingTiming);
                TestTrue(FString::Printf(TEXT("%s the converting poll matched too"), *Case), V == RawVerdict);
                TestTrue(FString::Printf(TEXT("%s the conversion succeeds"), *Case), FSensorAsyncReadback::ConvertToColor(RawFrame, Converted));
                TestTrue(FString::Printf(TEXT("%s raw poll + conversion = the converting poll, byte for byte"), *Case), SameBytes(Converted, Polled));
                TArray<FColor> Reference;
                Reference.SetNumUninitialized(Width * Height);
                FMemory::Memcpy(Reference.GetData(), Tight.GetData(), Tight.Num());
                TestTrue(FString::Printf(TEXT("%s ...and the bytes as they are"), *Case), SameBytes(Converted, Reference));
            }
            else
            {
                TArray<FLinearColor> Polled, Converted;
                const FSensorAsyncReadback::EFramePollVerdict V = Converting.PollResultForFrameHDR(5, Polled, ConvertingTiming);
                TestTrue(FString::Printf(TEXT("%s the converting poll matched too"), *Case), V == RawVerdict);
                TestTrue(FString::Printf(TEXT("%s the conversion succeeds"), *Case), FSensorAsyncReadback::ConvertToLinear(RawFrame, Converted));
                TestTrue(FString::Printf(TEXT("%s raw poll + conversion = the converting poll, byte for byte"), *Case), SameBytes(Converted, Polled));
                TArray<FLinearColor> Reference;
                Reference.SetNumUninitialized(Width * Height);
                if (Format == ESensorReadbackFormat::Hdr32f)
                {
                    FMemory::Memcpy(Reference.GetData(), Tight.GetData(), Tight.Num());
                }
                else
                {
                    const FFloat16Color* Halves = reinterpret_cast<const FFloat16Color*>(Tight.GetData());
                    for (int32 i = 0; i < Width * Height; ++i) { Reference[i] = FLinearColor(Halves[i]); }
                }
                TestTrue(FString::Printf(TEXT("%s ...and a serial conversion"), *Case), SameBytes(Converted, Reference));
            }
            TestTrue(FString::Printf(TEXT("%s the same timing"), *Case), SameTiming(RawTiming, ConvertingTiming) && SameTiming(RawTiming, LandedTiming(5)));
        }
    }

    // An Hdr16f frame of two chunks (RS::ForEachPixelParallel's 16384 pixels each; every raster above is one, where
    // ParallelFor takes its single-threaded path), converted where a sensor on the frame worker converts it: inside a
    // frame's computing on a pool thread, while the game thread is blocked in the worker's Flush. The widen's
    // ParallelFor then runs from a pool thread with the game thread waiting on it: it must finish (no deadlock) and give
    // the converting poll's pixels.
    {
        constexpr int32 BigWidth = 256;
        constexpr int32 BigHeight = 128;   // 32768 pixels: two chunks
        const ESensorReadbackFormat Format = ESensorReadbackFormat::Hdr16f;
        const TArray<uint8> Tight = MakeStagingRows(Format, BigWidth, BigHeight, BigWidth * FSensorAsyncReadback::GetBytesPerPixel(Format));
        FSensorAsyncReadback Converting;
        FSensorAsyncReadback Raw;
        if (!TestTrue(TEXT("[two chunks] precondition: both queues initialize"),
            Converting.Initialize(BigWidth, BigHeight, Format) && Raw.Initialize(BigWidth, BigHeight, Format))) { return false; }
        Converting.AddLandedFrameForTest(LandedTiming(7), TArray<uint8>(Tight));
        Raw.AddLandedFrameForTest(LandedTiming(7), TArray<uint8>(Tight));
        TArray<FLinearColor> Polled;
        FSensorTimingInfo Timing;
        FSensorReadbackFrame RawFrame;
        if (!TestTrue(TEXT("[two chunks] precondition: both polls match"),
            Converting.PollResultForFrameHDR(7, Polled, Timing) == FSensorAsyncReadback::EFramePollVerdict::Matched
            && Raw.PollRawForFrame(7, RawFrame, Timing) == FSensorAsyncReadback::EFramePollVerdict::Matched)) { return false; }

        TSensorFrameWorker<TArray<FLinearColor>> Worker(1);
        const uint32 GameThreadId = FPlatformTLS::GetCurrentThreadId();
        TSharedRef<uint32, ESPMode::ThreadSafe> ComputeThreadId = MakeShared<uint32, ESPMode::ThreadSafe>(GameThreadId);
        TestTrue(TEXT("[two chunks] the frame is submitted"), Worker.Submit(7, [RawFrame = MoveTemp(RawFrame), ComputeThreadId]()
        {
            *ComputeThreadId = FPlatformTLS::GetCurrentThreadId();
            TArray<FLinearColor> Out;
            FSensorAsyncReadback::ConvertToLinear(RawFrame, Out);
            return Out;
        }));
        TArray<FLinearColor> OnWorker;
        Worker.Flush([&OnWorker](int64, TArray<FLinearColor>&& Result) { OnWorker = MoveTemp(Result); });
        if (FSensorFrameWorker::GetPoolThreadCount() > 0)
        {
            TestTrue(TEXT("[two chunks] the conversion ran on a pool thread, not the game thread"), *ComputeThreadId != GameThreadId);
        }
        TestTrue(TEXT("[two chunks] the pool thread's conversion = the converting poll, byte for byte"), SameBytes(OnWorker, Polled));
        TArray<FLinearColor> Reference;
        Reference.SetNumUninitialized(BigWidth * BigHeight);
        const FFloat16Color* Halves = reinterpret_cast<const FFloat16Color*>(Tight.GetData());
        for (int32 i = 0; i < BigWidth * BigHeight; ++i) { Reference[i] = FLinearColor(Halves[i]); }
        TestTrue(TEXT("[two chunks] ...and a serial conversion"), SameBytes(OnWorker, Reference));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRawPollHandsBufferOverTest,
    "RealisticSensors.AsyncReadback.RawPoll.HandsTheBufferOver", TestFlags)

bool FRSRawPollHandsBufferOverTest::RunTest(const FString& Parameters)
{
    constexpr int32 Width = 16;
    constexpr int32 Height = 4;
    FSensorAsyncReadback Queue;
    if (!TestTrue(TEXT("precondition: the queue initializes"), Queue.Initialize(Width, Height, ESensorReadbackFormat::Hdr16f))) { return false; }
    TArray<uint8> Bytes = MakeStagingRows(ESensorReadbackFormat::Hdr16f, Width, Height, Width * 8);
    const uint8* Landed = Bytes.GetData();
    Queue.AddLandedFrameForTest(LandedTiming(2), MoveTemp(Bytes));

    FSensorReadbackFrame Frame;
    FSensorTimingInfo Timing;
    TestTrue(TEXT("the raw poll matched"), Queue.PollRawForFrame(2, Frame, Timing) == FSensorAsyncReadback::EFramePollVerdict::Matched);
    TestTrue(TEXT("its bytes are the landed buffer itself (moved, not copied)"), Frame.Bytes.GetData() == Landed);
    TestTrue(TEXT("the frame left the queue"), Queue.PollRawForFrame(2, Frame, Timing) == FSensorAsyncReadback::EFramePollVerdict::Pending);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRawPollVerdictsTest,
    "RealisticSensors.AsyncReadback.RawPoll.VerdictsAsConvertingPoll", TestFlags)

bool FRSRawPollVerdictsTest::RunTest(const FString& Parameters)
{
    using EVerdict = FSensorAsyncReadback::EFramePollVerdict;
    constexpr int32 Width = 8;
    constexpr int32 Height = 2;
    const TArray<uint8> Whole = MakeStagingRows(ESensorReadbackFormat::Hdr16f, Width, Height, Width * 8);
    FSensorAsyncReadback Converting;
    FSensorAsyncReadback Raw;
    if (!TestTrue(TEXT("precondition: both queues initialize"),
        Converting.Initialize(Width, Height, ESensorReadbackFormat::Hdr16f) && Raw.Initialize(Width, Height, ESensorReadbackFormat::Hdr16f))) { return false; }

    TArray<FLinearColor> Pixels;
    FSensorReadbackFrame Frame;
    FSensorTimingInfo Timing;
    TestTrue(TEXT("nothing landed: both Pending"),
        Converting.PollResultForFrameHDR(1, Pixels, Timing) == EVerdict::Pending && Raw.PollRawForFrame(1, Frame, Timing) == EVerdict::Pending);

    Converting.AddLandedFrameForTest(LandedTiming(3), TArray<uint8>(Whole));
    Raw.AddLandedFrameForTest(LandedTiming(3), TArray<uint8>(Whole));
    TestTrue(TEXT("a newer frame landed: both Missed"),
        Converting.PollResultForFrameHDR(1, Pixels, Timing) == EVerdict::Missed && Raw.PollRawForFrame(1, Frame, Timing) == EVerdict::Missed);

    // Frame 3 is whole; frame 4 is one byte short.
    TArray<uint8> Short = Whole;
    Short.Pop();
    Converting.AddLandedFrameForTest(LandedTiming(4), TArray<uint8>(Short));
    Raw.AddLandedFrameForTest(LandedTiming(4), TArray<uint8>(Short));
    AddExpectedMessagePlain(TEXT("HDR payload for frame 4 had"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("SensorAsyncReadback: payload for frame 4 had"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    Pixels.Init(FLinearColor::White, 3);
    Frame = FSensorReadbackFrame();
    Frame.Width = 99;
    FSensorTimingInfo ConvertingTiming, RawTiming;
    TestTrue(TEXT("a payload of the wrong size: both Missed"),
        Converting.PollResultForFrameHDR(4, Pixels, ConvertingTiming) == EVerdict::Missed && Raw.PollRawForFrame(4, Frame, RawTiming) == EVerdict::Missed);
    TestEqual(TEXT("...the converting poll empties its pixels"), Pixels.Num(), 0);
    TestTrue(TEXT("...the raw poll leaves its frame as it was"), Frame.Width == 99 && Frame.Bytes.Num() == 0);
    TestTrue(TEXT("...both write the frame's timing"), SameTiming(ConvertingTiming, LandedTiming(4)) && SameTiming(RawTiming, LandedTiming(4)));
    TestTrue(TEXT("...and both consumed it (and frame 3, older, as stale)"),
        Converting.PollResultForFrameHDR(4, Pixels, Timing) == EVerdict::Pending && Raw.PollRawForFrame(4, Frame, Timing) == EVerdict::Pending);

    // A conversion refuses the other kind's frame.
    FSensorReadbackFrame Hdr;
    Hdr.Format = ESensorReadbackFormat::Hdr16f;
    Hdr.Width = Width;
    Hdr.Height = Height;
    Hdr.Bytes = Whole;
    TArray<FColor> Colors;
    Colors.Init(FColor::Red, 2);
    TestFalse(TEXT("ConvertToColor refuses an HDR frame"), FSensorAsyncReadback::ConvertToColor(Hdr, Colors));
    TestEqual(TEXT("...and empties its pixels"), Colors.Num(), 0);
    FSensorReadbackFrame Ldr = Hdr;
    Ldr.Format = ESensorReadbackFormat::Ldr8;
    Ldr.Bytes.SetNum(Width * Height * 4);
    Pixels.Init(FLinearColor::White, 2);
    TestFalse(TEXT("ConvertToLinear refuses an LDR frame"), FSensorAsyncReadback::ConvertToLinear(Ldr, Pixels));
    TestEqual(TEXT("...and empties its pixels"), Pixels.Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRawPollUnderPoisonTest,
    "RealisticSensors.AsyncReadback.RawPoll.UnderPoisonedRecycler", TestFlags)

bool FRSRawPollUnderPoisonTest::RunTest(const FString& Parameters)
{
    constexpr int32 Width = 256;
    constexpr int32 Height = 256;
    constexpr int32 N = Width * Height;
    const ESensorReadbackFormat Formats[] = { ESensorReadbackFormat::Ldr8, ESensorReadbackFormat::Hdr16f, ESensorReadbackFormat::Hdr32f };
    for (const ESensorReadbackFormat Format : Formats)
    {
        const int32 Stride = Width * FSensorAsyncReadback::GetBytesPerPixel(Format);
        const TArray<uint8> Tight = CopyTaskBytes(MakeStagingRows(Format, Width, Height, Stride), Format, Width, Height, Stride);
        // NOTE: the serial conversion written out (memcpy for Ldr8 and Hdr32f, FLinearColor(FFloat16Color) per pixel for
        // Hdr16f), in plain arrays the recycler never touches.
        TArray<FColor> WantLdr;
        TArray<FLinearColor> WantHdr;
        if (Format == ESensorReadbackFormat::Ldr8)
        {
            WantLdr.SetNumUninitialized(N);
            FMemory::Memcpy(WantLdr.GetData(), Tight.GetData(), Tight.Num());
        }
        else if (Format == ESensorReadbackFormat::Hdr32f)
        {
            WantHdr.SetNumUninitialized(N);
            FMemory::Memcpy(WantHdr.GetData(), Tight.GetData(), Tight.Num());
        }
        else
        {
            const FFloat16Color* Halves = reinterpret_cast<const FFloat16Color*>(Tight.GetData());
            WantHdr.SetNumUninitialized(N);
            for (int32 i = 0; i < N; ++i) { WantHdr[i] = FLinearColor(Halves[i]); }
        }

        RealisticSensorsTests::FScopedRecycler Poisoned(/*bPoison*/ true);
        if (!TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays exists"), Poisoned.bPoisonFound)) { return false; }
        RealisticSensorsTests::PreloadRecycler<FColor>(N, 2);
        RealisticSensorsTests::PreloadRecycler<FLinearColor>(N, 2);
        FSensorAsyncReadback Queue;
        Queue.Initialize(Width, Height, Format);
        Queue.AddLandedFrameForTest(LandedTiming(0), TArray<uint8>(Tight));
        Queue.AddLandedFrameForTest(LandedTiming(1), TArray<uint8>(Tight));
        FSensorReadbackFrame Raw;
        FSensorTimingInfo Timing;
        TestTrue(FString::Printf(TEXT("[%s] precondition: the raw poll matches"), FormatName(Format)),
            Queue.PollRawForFrame(0, Raw, Timing) == FSensorAsyncReadback::EFramePollVerdict::Matched);
        if (Format == ESensorReadbackFormat::Ldr8)
        {
            TArray<FColor> Converted;
            TestTrue(TEXT("[Ldr8] the conversion succeeds"), FSensorAsyncReadback::ConvertToColor(Raw, Converted));
            TestTrue(TEXT("[Ldr8, recycler poisoned] the raw poll's conversion is the serial one"), SameBytes(Converted, WantLdr));
            TArray<FColor> Polled;
            TestTrue(TEXT("[Ldr8] precondition: the converting poll matches"),
                Queue.PollResultForFrame(1, Polled, Timing) == FSensorAsyncReadback::EFramePollVerdict::Matched);
            TestTrue(TEXT("[Ldr8, recycler poisoned] the converting poll is the serial one"), SameBytes(Polled, WantLdr));
        }
        else
        {
            TArray<FLinearColor> Converted;
            TestTrue(FString::Printf(TEXT("[%s] the conversion succeeds"), FormatName(Format)), FSensorAsyncReadback::ConvertToLinear(Raw, Converted));
            TestTrue(FString::Printf(TEXT("[%s, recycler poisoned] the raw poll's conversion is the serial one"), FormatName(Format)),
                SameBytes(Converted, WantHdr));
            TArray<FLinearColor> Polled;
            TestTrue(FString::Printf(TEXT("[%s] precondition: the converting poll matches"), FormatName(Format)),
                Queue.PollResultForFrameHDR(1, Polled, Timing) == FSensorAsyncReadback::EFramePollVerdict::Matched);
            TestTrue(FString::Printf(TEXT("[%s, recycler poisoned] the converting poll is the serial one"), FormatName(Format)),
                SameBytes(Polled, WantHdr));
        }
        const int64 Reused = RS::RecycledArrays::GetStats().TakesReused;
        TestTrue(FString::Printf(TEXT("[%s] recycled arrays were taken (%lld; else this proves nothing)"), FormatName(Format), Reused), Reused >= 2);
        Queue.Shutdown();
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
