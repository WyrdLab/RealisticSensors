// Tests for the GPU-staging-buffer row de-pitch.
//
// PURPOSE
// GPU staging textures pad every row for alignment, so the mapped buffer's
// stride is >= the image's. FSensorAsyncReadback::DePitchRows strips that
// padding. It is the one part of the readback copy that can be wrong in a way
// nothing else catches: a wrong stride does not crash and does not fail a
// readback — it produces a sheared image that still exports, still opens, and
// still looks like a render. Every other failure in that path (a null Lock, a
// short staging surface, a byte-count mismatch) is caught by an explicit check
// and logged.
//
// The rest of the copy path cannot be unit-tested without an RHI, which is why
// DePitchRows is a static free function taking raw pointers: it is the seam
// that makes the untestable part small. The one test of the whole path,
// AsyncReadback.Pool.ReusedStagingKeepsEachFramesPixels (at the end), needs a
// real RHI and says NOT RUN under -nullrhi.
//
// HOW TO RUN
//   See the header of WorldLabelTablesTests.cpp for the full command line
//   and the two traps in it (`-run=Automation` does not work on this install;
//   the report is UTF-8 with BOM). Substitute the filter
//   RealisticSensors.AsyncReadback.

#include "Misc/AutomationTest.h"
#include "Core/SensorAsyncReadback.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Misc/App.h"
#include "UObject/Package.h"
#include "RenderingThread.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** Fill a pitched source so every byte encodes (row, column) unambiguously. */
    TArray<uint8> MakePitchedSource(int32 Height, int32 DstStrideBytes, int32 SrcPitchBytes)
    {
        TArray<uint8> Src;
        Src.SetNumZeroed(SrcPitchBytes * Height);

        for (int32 Y = 0; Y < Height; ++Y)
        {
            for (int32 X = 0; X < SrcPitchBytes; ++X)
            {
                // Real pixel bytes are 1..DstStride; padding is 0xFF so a copy
                // that reads padding as pixels is visible in the comparison.
                Src[Y * SrcPitchBytes + X] =
                    (X < DstStrideBytes) ? static_cast<uint8>((Y * 31 + X) & 0x7F) : 0xFF;
            }
        }
        return Src;
    }

    bool RowsMatch(const TArray<uint8>& Dst, int32 Height, int32 DstStrideBytes)
    {
        for (int32 Y = 0; Y < Height; ++Y)
        {
            for (int32 X = 0; X < DstStrideBytes; ++X)
            {
                if (Dst[Y * DstStrideBytes + X] != static_cast<uint8>((Y * 31 + X) & 0x7F))
                {
                    return false;
                }
            }
        }
        return true;
    }
}

// ============================================================================
// Padded rows
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSensorAsyncReadbackDePitchPaddedTest,
    "RealisticSensors.AsyncReadback.DePitchStripsRowPadding", TestFlags)

bool FSensorAsyncReadbackDePitchPaddedTest::RunTest(const FString& Parameters)
{
    // 60 px wide RGBA8 image (240 B) in a buffer padded to a 256-byte row.
    //
    // The width matters: an earlier version of this test used 64 px, whose
    // 256-byte row happened to EQUAL the pitch. It exercised the unpadded
    // memcpy path under a name promising the padded one, and passed against a
    // deliberately broken de-pitch. Keep DstStrideBytes != SrcPitchBytes here.
    const int32 Height = 17;               // deliberately not a power of two
    const int32 DstStrideBytes = 60 * 4;
    const int32 SrcPitchBytes = 256;

    const TArray<uint8> Src = MakePitchedSource(Height, DstStrideBytes, SrcPitchBytes);

    TArray<uint8> Dst;
    Dst.SetNumZeroed(DstStrideBytes * Height);

    TestTrue(TEXT("DePitchRows succeeds on a padded buffer"),
        FSensorAsyncReadback::DePitchRows(Src.GetData(), SrcPitchBytes, DstStrideBytes,
                                          Height, Dst.GetData()));

    TestTrue(TEXT("every row lands at its own offset, padding stripped"),
        RowsMatch(Dst, Height, DstStrideBytes));

    return true;
}

// ============================================================================
// Unpadded rows (the single-memcpy path)
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSensorAsyncReadbackDePitchUnpaddedTest,
    "RealisticSensors.AsyncReadback.DePitchHandlesUnpaddedBuffer", TestFlags)

bool FSensorAsyncReadbackDePitchUnpaddedTest::RunTest(const FString& Parameters)
{
    const int32 Height = 8;
    const int32 DstStrideBytes = 32 * 8;   // HDR: 32 px of FFloat16Color
    const int32 SrcPitchBytes = DstStrideBytes;

    const TArray<uint8> Src = MakePitchedSource(Height, DstStrideBytes, SrcPitchBytes);

    TArray<uint8> Dst;
    Dst.SetNumZeroed(DstStrideBytes * Height);

    TestTrue(TEXT("DePitchRows succeeds when pitch == stride"),
        FSensorAsyncReadback::DePitchRows(Src.GetData(), SrcPitchBytes, DstStrideBytes,
                                          Height, Dst.GetData()));

    TestTrue(TEXT("the whole-image memcpy path produces identical bytes"),
        RowsMatch(Dst, Height, DstStrideBytes));

    return true;
}

// ============================================================================
// Last row (the boundary a row loop gets wrong)
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSensorAsyncReadbackDePitchLastRowTest,
    "RealisticSensors.AsyncReadback.DePitchCopiesTheFinalRow", TestFlags)

bool FSensorAsyncReadbackDePitchLastRowTest::RunTest(const FString& Parameters)
{
    // An off-by-one in the row loop leaves the last row untouched, which is
    // invisible in an image but is exactly the bug this test exists to catch.
    const int32 Height = 5;
    const int32 DstStrideBytes = 16;
    const int32 SrcPitchBytes = 24;

    const TArray<uint8> Src = MakePitchedSource(Height, DstStrideBytes, SrcPitchBytes);

    TArray<uint8> Dst;
    Dst.Init(0xAA, DstStrideBytes * Height);   // poison, so "untouched" is detectable

    TestTrue(TEXT("DePitchRows succeeds"),
        FSensorAsyncReadback::DePitchRows(Src.GetData(), SrcPitchBytes, DstStrideBytes,
                                          Height, Dst.GetData()));

    const int32 LastRowStart = (Height - 1) * DstStrideBytes;
    for (int32 X = 0; X < DstStrideBytes; ++X)
    {
        TestEqual(FString::Printf(TEXT("last row byte %d was written"), X),
            Dst[LastRowStart + X], static_cast<uint8>(((Height - 1) * 31 + X) & 0x7F));
    }

    return true;
}

// ============================================================================
// Degenerate arguments
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSensorAsyncReadbackDePitchRejectsBadArgsTest,
    "RealisticSensors.AsyncReadback.DePitchRejectsDegenerateArguments", TestFlags)

bool FSensorAsyncReadbackDePitchRejectsBadArgsTest::RunTest(const FString& Parameters)
{
    const int32 Height = 4;
    const int32 DstStrideBytes = 16;
    const int32 SrcPitchBytes = 32;

    const TArray<uint8> Src = MakePitchedSource(Height, DstStrideBytes, SrcPitchBytes);

    TArray<uint8> Dst;
    Dst.SetNumZeroed(DstStrideBytes * Height);

    TestFalse(TEXT("null source is rejected"),
        FSensorAsyncReadback::DePitchRows(nullptr, SrcPitchBytes, DstStrideBytes,
                                          Height, Dst.GetData()));

    TestFalse(TEXT("null destination is rejected"),
        FSensorAsyncReadback::DePitchRows(Src.GetData(), SrcPitchBytes, DstStrideBytes,
                                          Height, nullptr));

    TestFalse(TEXT("zero height is rejected"),
        FSensorAsyncReadback::DePitchRows(Src.GetData(), SrcPitchBytes, DstStrideBytes,
                                          0, Dst.GetData()));

    // A source pitch NARROWER than the destination stride means the caller
    // computed one of them wrong. Copying anyway would read past each row's end
    // and still produce an image, so this must fail rather than best-effort.
    TestFalse(TEXT("a pitch narrower than the destination stride is rejected"),
        FSensorAsyncReadback::DePitchRows(Src.GetData(), DstStrideBytes - 1, DstStrideBytes,
                                          Height, Dst.GetData()));

    return true;
}

// ---------------------------------------------------------------------------
// PlanSeek — the pure decision core of frame-targeted polling (ADR-0025).
// Shorthand: E(frame, complete, failed).
// ---------------------------------------------------------------------------
namespace
{
    using FSnap = FSensorAsyncReadback::FFrameEntrySnapshot;
    using EVerdict = FSensorAsyncReadback::EFramePollVerdict;

    FSnap E(int64 Frame, bool bComplete, bool bFailed = false)
    {
        FSnap S; S.Frame = Frame; S.bComplete = bComplete; S.bFailed = bFailed; return S;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsPlanSeekExactMatchTest,
    "RealisticSensors.AsyncReadback.PlanSeek.ExactMatch", TestFlags)

bool FRsPlanSeekExactMatchTest::RunTest(const FString& Parameters)
{
    const auto Plan = FSensorAsyncReadback::PlanSeek({ E(5, true) }, 5);
    TestEqual(TEXT("verdict"), (int)Plan.Verdict, (int)EVerdict::Matched);
    TestEqual(TEXT("match index"), Plan.MatchIndex, 0);
    TestEqual(TEXT("no drops"), Plan.DropIndices.Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsPlanSeekDropsStaleThenMatchesTest,
    "RealisticSensors.AsyncReadback.PlanSeek.DropsStaleThenMatches", TestFlags)

bool FRsPlanSeekDropsStaleThenMatchesTest::RunTest(const FString& Parameters)
{
    // The cube's measured seed: stale 0 sitting in front of the wanted 1.
    const auto Plan = FSensorAsyncReadback::PlanSeek({ E(0, true), E(1, true) }, 1);
    TestEqual(TEXT("verdict"), (int)Plan.Verdict, (int)EVerdict::Matched);
    TestEqual(TEXT("match index"), Plan.MatchIndex, 1);
    TestEqual(TEXT("one stale drop"), Plan.StaleDropped, 1);
    TestEqual(TEXT("drop index 0"), Plan.DropIndices[0], 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsPlanSeekPendingTest,
    "RealisticSensors.AsyncReadback.PlanSeek.Pending", TestFlags)

bool FRsPlanSeekPendingTest::RunTest(const FString& Parameters)
{
    // Empty queue → Pending.
    TestEqual(TEXT("empty"), (int)FSensorAsyncReadback::PlanSeek({}, 3).Verdict,
              (int)EVerdict::Pending);
    // Target present but its copy not complete → Pending, nothing dropped.
    const auto Plan = FSensorAsyncReadback::PlanSeek({ E(3, false) }, 3);
    TestEqual(TEXT("incomplete target"), (int)Plan.Verdict, (int)EVerdict::Pending);
    TestEqual(TEXT("no drops"), Plan.DropIndices.Num(), 0);
    // Older entry still copying: skipped, never dropped (D3).
    const auto Plan2 = FSensorAsyncReadback::PlanSeek({ E(2, false) }, 3);
    TestEqual(TEXT("incomplete older"), (int)Plan2.Verdict, (int)EVerdict::Pending);
    TestEqual(TEXT("no drops (D3)"), Plan2.DropIndices.Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsPlanSeekMissedTest,
    "RealisticSensors.AsyncReadback.PlanSeek.Missed", TestFlags)

bool FRsPlanSeekMissedTest::RunTest(const FString& Parameters)
{
    // A newer entry — even an incomplete one — proves the target can never arrive.
    const auto Plan = FSensorAsyncReadback::PlanSeek({ E(4, false) }, 3);
    TestEqual(TEXT("newer incomplete → Missed"), (int)Plan.Verdict, (int)EVerdict::Missed);
    TestEqual(TEXT("newer entry NOT dropped"), Plan.DropIndices.Num(), 0);
    // Stale entries in front of the newer one still get dropped on the way.
    const auto Plan2 = FSensorAsyncReadback::PlanSeek({ E(1, true), E(4, true) }, 3);
    TestEqual(TEXT("verdict"), (int)Plan2.Verdict, (int)EVerdict::Missed);
    TestEqual(TEXT("stale dropped"), Plan2.StaleDropped, 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsPlanSeekFailedCopyTest,
    "RealisticSensors.AsyncReadback.PlanSeek.FailedCopy", TestFlags)

bool FRsPlanSeekFailedCopyTest::RunTest(const FString& Parameters)
{
    // The target's own copy failed → dropped, and Missed (it can never arrive) (D2).
    const auto Plan = FSensorAsyncReadback::PlanSeek({ E(3, true, true) }, 3);
    TestEqual(TEXT("verdict"), (int)Plan.Verdict, (int)EVerdict::Missed);
    TestEqual(TEXT("failed dropped"), Plan.FailedDropped, 1);
    // A failed OLDER entry is cleaned up and the real target still matches.
    const auto Plan2 = FSensorAsyncReadback::PlanSeek({ E(2, true, true), E(3, true) }, 3);
    TestEqual(TEXT("verdict"), (int)Plan2.Verdict, (int)EVerdict::Matched);
    TestEqual(TEXT("failed dropped"), Plan2.FailedDropped, 1);
    TestEqual(TEXT("match index"), Plan2.MatchIndex, 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsPlanSeekLateTargetTest,
    "RealisticSensors.AsyncReadback.PlanSeek.LateTargetIsPending", TestFlags)

bool FRsPlanSeekLateTargetTest::RunTest(const FString& Parameters)
{
    // The target is present but its copy has not landed, and a newer entry
    // exists. That is a LATE target, not a lost one — it used to read as Missed, which is how
    // thermal frame 0 lost its material-id mask to a one-tick-late id copy.
    const auto Plan = FSensorAsyncReadback::PlanSeek({ E(3, false), E(4, false) }, 3);
    TestEqual(TEXT("late target → Pending"), (int)Plan.Verdict, (int)EVerdict::Pending);
    TestEqual(TEXT("nothing dropped"), Plan.DropIndices.Num(), 0);
    // Absent target with a newer entry is still Missed.
    TestEqual(TEXT("absent target, newer present → Missed"),
        (int)FSensorAsyncReadback::PlanSeek({ E(4, false) }, 3).Verdict, (int)EVerdict::Missed);
    return true;
}

// ----------------------------------------------------------------------------
// The pooled readbacks and the copy on a worker (perf fix 3c), on a real RHI.
//
//   AsyncReadback.Pool.ReusedStagingKeepsEachFramesPixels
//       24 frames, each a 50x20 RGBA16f render target of its own cleared to its own exact-in-half colour
//       (rows of 400 bytes in a 512-byte staging pitch, so the worker's copy de-pitches), read back in
//       batches of 1, then 4, then 7 in flight: every frame holds ITS colour in every pixel, and the
//       queue creates at most 13 staging readbacks for the 24 (it was one per frame): the bound below. Under
//       -nullrhi nothing is read back: NOT RUN (the full lane's cpp-gpu step runs it).
//   HOW TO RUN: as DVSGpuReadbackTests.cpp says, with the filter RealisticSensors.AsyncReadback.Pool.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSAsyncReadbackPoolKeepsFramesTest,
    "RealisticSensors.AsyncReadback.Pool.ReusedStagingKeepsEachFramesPixels",
    TestFlags)

bool FRSAsyncReadbackPoolKeepsFramesTest::RunTest(const FString& Parameters)
{
    if (!FApp::CanEverRender())
    {
        AddWarning(TEXT("NOT RUN: under NullRHI nothing is read back, so this test checked nothing. It runs with a "
                        "real RHI only: -RenderOffScreen (command at the top of DVSGpuReadbackTests.cpp)"));
        return true;
    }
    constexpr int32 W = 50;
    constexpr int32 H = 20;
    // A target per frame: a resource takes its clear colour when it is created
    // (FTextureRenderTarget2DResource copies the owner's ClearColor), so a colour per frame is a target per frame.
    // The queue's staging readbacks do not care which texture they copy, only its size and format.
    TArray<UTextureRenderTarget2D*> Targets;
    const auto MakeTarget = [&Targets](const FLinearColor& Color)
    {
        UTextureRenderTarget2D* RT = NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient);
        RT->AddToRoot();
        RT->RenderTargetFormat = ETextureRenderTargetFormat::RTF_RGBA16f;
        RT->ClearColor = Color;
        RT->InitAutoFormat(W, H);
        RT->UpdateResourceImmediate(true);
        Targets.Add(RT);
        return RT;
    };

    FSensorAsyncReadback Queue;
    if (!TestTrue(TEXT("the queue initializes"), Queue.Initialize(W, H, ESensorReadbackFormat::Hdr16f)))
    {
        return false;
    }
    // Multiples of 1/32 and 1/4: exact in half precision, so the widened pixels equal them exactly.
    const auto ColorOf = [](int32 Frame)
    {
        return FLinearColor(Frame / 32.0f, 1.0f - Frame / 32.0f, 0.25f * (Frame % 4), 1.0f);
    };

    int32 Frame = 0;
    int32 Wrong = 0;
    for (const int32 Batch : { 1, 1, 1, 4, 4, 7, 6 })
    {
        const int32 First = Frame;
        for (int32 i = 0; i < Batch; ++i, ++Frame)
        {
            UTextureRenderTarget2D* RT = MakeTarget(ColorOf(Frame));
            FlushRenderingCommands();   // its RHI texture is made on the render thread; the enqueue reads it here
            FSensorTimingInfo Timing;
            Timing.FrameNumber = Frame;
            TestTrue(FString::Printf(TEXT("frame %d is queued"), Frame), Queue.EnqueueReadback(RT, Timing));
        }
        Queue.FlushPending();
        for (int32 F = First; F < Frame; ++F)
        {
            TArray<FLinearColor> Pixels;
            FSensorTimingInfo Out;
            const auto Verdict = Queue.PollResultForFrameHDR(F, Pixels, Out);
            if (!TestEqual(FString::Printf(TEXT("frame %d matched"), F), static_cast<int32>(Verdict),
                    static_cast<int32>(FSensorAsyncReadback::EFramePollVerdict::Matched))
                || !TestEqual(TEXT("its pixel count"), Pixels.Num(), W * H))
            {
                ++Wrong;
                continue;
            }
            const FLinearColor Want = ColorOf(F);
            const int32 Off = Pixels.FilterByPredicate([&Want](const FLinearColor& P) { return P != Want; }).Num();
            if (Off > 0)
            {
                AddError(FString::Printf(TEXT("frame %d: %d of %d pixels are not its colour (first %s, want %s)"),
                    F, Off, W * H, *Pixels[0].ToString(), *Want.ToString()));
                ++Wrong;
            }
        }
    }
    TestEqual(TEXT("every frame held its own pixels"), Wrong, 0);
    AddInfo(FString::Printf(TEXT("%d frames, %d staging readbacks created"), Frame, Queue.GetReadbacksCreated()));
    // NOTE: a bound that holds whatever the render thread's timing, not a typical count (one real-RHI run created 11,
    // a model of the Unlock timing gives 9 to 13). A readback retired in batch k (its frame polled) is back in the
    // pool before batch k + 2 enqueues: batch k + 1's FlushPending issues its Unlock and FlushRenderingCommands runs
    // it, and batch k + 1's polls refresh the retiring list, which moves an unlocked readback to the pool. So a batch's
    // requests need at most its own size plus the previous batch's from new readbacks, and the queue creates at most
    // the largest such pair over the run: 7 + 6 = 13 (batches 1, 1, 1, 4, 4, 7, 6). The pool's cap (MaxPooledReadbacks,
    // 12) cannot add to that: before the last batch at most 4 + 7 = 11 readbacks exist.
    TestTrue(FString::Printf(TEXT("staging readbacks are reused: %d created for %d frames, at most 13"),
        Queue.GetReadbacksCreated(), Frame), Queue.GetReadbacksCreated() <= 13);
    Queue.Shutdown();
    for (UTextureRenderTarget2D* RT : Targets)
    {
        RT->RemoveFromRoot();
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
