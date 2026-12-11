// The owners of a whole-picture array give it back to RS::RecycledArrays (Core/RecycledArrays.h) exactly once, when
// they let it go, whether or not anything read it: a landed readback frame, the readback queue's request payload, a
// record's payload.
//
//   Core.RecycledArrays.Owners.ReadbackFrameGivesOnce
//       An FSensorReadbackFrame destroyed gives its bytes back once; a moved-from frame gives nothing (move
//       construction and move assignment); a copy gives its own copy, the original its bytes: two buffers, each once.
//   Core.RecycledArrays.Owners.QueueGivesWhatItLetsGo
//       FSensorAsyncReadback with landed frames: a frame discarded unpolled (what the rendezvous's whole-frame drop
//       and the "drop" backlog policy do: DiscardThrough) gives its bytes back; a raw poll moves them out (the queue
//       gives nothing) and the polled frame gives them when destroyed; a converting poll gives them back after its
//       conversion; frames still queued at Reset and at Shutdown (a sensor destroyed with frames in flight) give
//       theirs. Each buffer comes back once.
//   Core.RecycledArrays.Owners.CancelledFrameGivesOnce
//       A frame worker frame holding a landed frame, cancelled before it ran (the sensor destroyed or its frames
//       discarded), gives the bytes back once.
//   Core.RecycledArrays.Owners.PayloadGivesOnceAtLastRef
//       An image payload shared by two sinks gives its array back once, when the last reference goes, on the thread
//       that drops it (here another thread): LDR, HDR and binary; a deferred binary's produced bytes too, and one
//       never produced gives nothing; text and rows give nothing.
//
// WHAT IS DRIVEN
// The real types, with landed bytes taken from the recycler as FSensorAsyncReadback::IssueCopy takes them (under
// -nullrhi no copy runs: AddLandedFrameForTest lands them). Each test resets the recycler at its start and end.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Core.RecycledArrays.Owners;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestRecycledArrays.h"
#include "../TestFrameWorkerOwner.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorFrameWorker.h"
#include "Core/SensorSink.h"
#include "Async/Async.h"
#include "Misc/ScopeExit.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FScopedRecycler;
    namespace Recycled = RS::RecycledArrays;

    /** A 257x263 Ldr8 frame, just over MinKeptBytes of landed bytes. NOTE: odd primes, no sensor's raster: another
     *  thread's landed frames never share the key these tests read (FKeyStats), in a store the whole process uses. */
    constexpr int32 FrameW = 257;
    constexpr int32 FrameH = 263;
    constexpr int32 FrameBytes = FrameW * FrameH * 4;
    static_assert(FrameBytes >= Recycled::MinKeptBytes, "the test frame must be big enough to be kept");

    /** The frame's key: its landed bytes' count. */
    Recycled::FKeyStats FrameKey()
    {
        return Recycled::GetKeyStats<uint8>(FrameBytes);
    }

    /** Bounds only a broken run. */
    constexpr double SafetySeconds = 10.0;

    /** A landed Ldr8 frame whose bytes were taken from the recycler, as the readback's copy takes them. */
    FSensorReadbackFrame MakeLandedFrame(uint8 Fill)
    {
        FSensorReadbackFrame Frame;
        Frame.Format = ESensorReadbackFormat::Ldr8;
        Frame.Width = FrameW;
        Frame.Height = FrameH;
        Frame.Bytes = Recycled::Take<uint8>(FrameBytes);
        FMemory::Memset(Frame.Bytes.GetData(), Fill, FrameBytes);
        return Frame;
    }

    /** The idle buffers of the frame's count, taken until none is left (each is then freed). */
    TArray<const void*> DrainIdle()
    {
        TArray<const void*> Out;
        for (;;)
        {
            const int64 Before = FrameKey().TakesReused;
            const TArray<uint8> A = Recycled::Take<uint8>(FrameBytes);
            if (FrameKey().TakesReused == Before)
            {
                return Out;
            }
            Out.Add(A.GetData());
        }
    }

    /** Whether A and B hold the same buffers, each as often, in any order. */
    bool SameBuffers(const TArray<const void*>& A, const TArray<const void*>& B)
    {
        auto Sorted = [](const TArray<const void*>& In)
        {
            TArray<UPTRINT> Out;
            for (const void* P : In) { Out.Add(reinterpret_cast<UPTRINT>(P)); }
            Out.Sort();
            return Out;
        };
        return Sorted(A) == Sorted(B);
    }
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledOwnersFrameTest,
    "RealisticSensors.Core.RecycledArrays.Owners.ReadbackFrameGivesOnce", TestFlags)

bool FRSRecycledOwnersFrameTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    const void* Buffer = nullptr;
    {
        const FSensorReadbackFrame Frame = MakeLandedFrame(1);
        Buffer = Frame.Bytes.GetData();
        TestEqual(TEXT("[destroyed] nothing given while the frame lives"), FrameKey().Gives, int64(0));
    }
    TestEqual(TEXT("[destroyed] the frame gave its bytes back once"), FrameKey().GivesKept, int64(1));
    TestTrue(TEXT("[destroyed] they are the bytes the next copy takes"), SameBuffers(DrainIdle(), { Buffer }));

    RealisticSensorsTests::ResetRecycler();
    {
        FSensorReadbackFrame From = MakeLandedFrame(2);
        Buffer = From.Bytes.GetData();
        {
            const FSensorReadbackFrame To(MoveTemp(From));
            TestTrue(TEXT("[move construction] the bytes moved"), To.Bytes.GetData() == Buffer && From.Bytes.Num() == 0);
        }
        TestEqual(TEXT("[move construction] the frame moved to gave them once"), FrameKey().Gives, int64(1));
        FSensorReadbackFrame Assigned;
        FSensorReadbackFrame Source = MakeLandedFrame(3);
        const void* SourceBuffer = Source.Bytes.GetData();
        Assigned = MoveTemp(Source);
        TestTrue(TEXT("[move assignment] the bytes moved"), Assigned.Bytes.GetData() == SourceBuffer && Source.Bytes.Num() == 0);
        TestEqual(TEXT("[move assignment] nothing given by the move"), FrameKey().Gives, int64(1));
    }
    // (The second frame took the array the first gave back, so one array is idle: given twice, by two frames, once each.)
    TestEqual(TEXT("[moved-from frames give nothing] two frames' bytes given, once each"), FrameKey().Gives, int64(2));
    TestEqual(TEXT("[moved-from frames give nothing] both kept"), FrameKey().GivesKept, int64(2));

    RealisticSensorsTests::ResetRecycler();
    const void* CopyBuffer = nullptr;
    {
        const FSensorReadbackFrame Original = MakeLandedFrame(4);
        const FSensorReadbackFrame Copy(Original);
        Buffer = Original.Bytes.GetData();
        CopyBuffer = Copy.Bytes.GetData();
        TestTrue(TEXT("[copy] the copy has its own bytes, equal"), CopyBuffer != Buffer && Copy.Bytes == Original.Bytes);
    }
    TestEqual(TEXT("[copy] two gives, one each"), FrameKey().GivesKept, int64(2));
    TestTrue(TEXT("[copy] two different buffers came back, never one twice"), SameBuffers(DrainIdle(), { Buffer, CopyBuffer }));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledOwnersQueueTest,
    "RealisticSensors.Core.RecycledArrays.Owners.QueueGivesWhatItLetsGo", TestFlags)

bool FRSRecycledOwnersQueueTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    FSensorAsyncReadback Queue;
    if (!TestTrue(TEXT("precondition: the queue initializes"), Queue.Initialize(FrameW, FrameH, ESensorReadbackFormat::Ldr8)))
    {
        return false;
    }
    TArray<const void*> Landed;
    auto Land = [&Queue, &Landed](int64 Frame)
    {
        FSensorTimingInfo Timing;
        Timing.FrameNumber = Frame;
        FSensorReadbackFrame F = MakeLandedFrame(static_cast<uint8>(Frame));
        Landed.Add(F.Bytes.GetData());
        Queue.AddLandedFrameForTest(Timing, MoveTemp(F.Bytes));
    };
    Land(0);
    Land(1);
    Land(2);
    Land(3);
    TestEqual(TEXT("precondition: nothing given while the frames are queued"), FrameKey().Gives, int64(0));

    int32 Ready = 0, Failed = 0, InFlight = 0;
    Queue.DiscardThrough(0, Ready, Failed, InFlight);
    TestEqual(TEXT("precondition: frame 0 was discarded landed"), Ready, 1);
    TestEqual(TEXT("[discarded unpolled] its bytes given back"), FrameKey().GivesKept, int64(1));

    {
        FSensorReadbackFrame Polled;
        FSensorTimingInfo Timing;
        TestTrue(TEXT("precondition: frame 1 polls raw"), Queue.PollRawForFrame(1, Polled, Timing) == FSensorAsyncReadback::EFramePollVerdict::Matched);
        TestTrue(TEXT("[raw poll] the landed bytes moved out"), Polled.Bytes.GetData() == Landed[1]);
        TestEqual(TEXT("[raw poll] the queue gave nothing for them"), FrameKey().Gives, int64(1));
    }
    TestEqual(TEXT("[raw poll] the polled frame gave them when destroyed"), FrameKey().GivesKept, int64(2));

    {
        TArray<FColor> Pixels;
        FSensorTimingInfo Timing;
        TestTrue(TEXT("precondition: frame 2 polls converted"), Queue.PollResultForFrame(2, Pixels, Timing) == FSensorAsyncReadback::EFramePollVerdict::Matched);
        TestEqual(TEXT("[converting poll] the landed bytes given back after the conversion"), FrameKey().GivesKept, int64(3));
        bool bConverted = Pixels.Num() == FrameW * FrameH;
        for (const FColor& C : Pixels) { bConverted &= C == FColor(2, 2, 2, 2); }
        TestTrue(TEXT("[converting poll] the pixels are the frame's"), bConverted);
    }

    Queue.Reset();   // frame 3 still queued
    TestEqual(TEXT("[Reset] a queued frame's bytes given back"), FrameKey().GivesKept, int64(4));
    Land(4);
    Queue.Shutdown();
    TestEqual(TEXT("[Shutdown] a queued frame's bytes given back"), FrameKey().GivesKept, int64(5));
    TestEqual(TEXT("every give was kept, none twice"), FrameKey().Gives, int64(5));
    // Frame 4's bytes were taken from those given back before it, so the idle set is the distinct buffers.
    TArray<const void*> Distinct;
    for (const void* P : Landed) { Distinct.AddUnique(P); }
    TestTrue(TEXT("each landed buffer is idle once"), SameBuffers(DrainIdle(), Distinct));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledOwnersCancelledTest,
    "RealisticSensors.Core.RecycledArrays.Owners.CancelledFrameGivesOnce", TestFlags)

bool FRSRecycledOwnersCancelledTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    TSensorFrameWorker<int64> Worker;
    const FRSFrameWorkerGateRef Started = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    const FRSFrameWorkerGateRef Release = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    ON_SCOPE_EXIT { Release->Open(); };

    TestTrue(TEXT("precondition: frame 1 submitted"), Worker.Submit(1, [Started, Release]()
    {
        Started->Open();
        Release->WaitUnbounded();
        return int64(1);
    }));
    if (!TestTrue(TEXT("precondition: frame 1 holds the owner's turn"), Started->Wait(SafetySeconds))) { return false; }

    FSensorReadbackFrame Frame = MakeLandedFrame(9);
    const void* Buffer = Frame.Bytes.GetData();
    TestTrue(TEXT("precondition: frame 2 submitted, behind frame 1"), Worker.Submit(2, [Frame = MoveTemp(Frame)]()
    {
        return int64(Frame.Bytes.Num());
    }));
    TestEqual(TEXT("the frame moved into the computing gave nothing"), FrameKey().Gives, int64(0));

    Worker.Cancel();
    const double GiveUp = FPlatformTime::Seconds() + SafetySeconds;
    while (FrameKey().Gives == 0 && FPlatformTime::Seconds() < GiveUp)
    {
        FPlatformProcess::Sleep(0.001f);
    }
    TestEqual(TEXT("[cancelled before it ran] its landed bytes given back"), FrameKey().GivesKept, int64(1));

    Release->Open();
    const double Done = FPlatformTime::Seconds() + SafetySeconds;
    while (!FRSFrameWorkerTestAccess::AreAllFinished(Worker) && FPlatformTime::Seconds() < Done)
    {
        FPlatformProcess::Sleep(0.001f);
    }
    Worker.Flush([](int64, int64&&) {});
    TestEqual(TEXT("once: nothing more given after frame 1 finished"), FrameKey().Gives, int64(1));
    TestTrue(TEXT("the bytes given are the frame's"), SameBuffers(DrainIdle(), { Buffer }));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledOwnersPayloadTest,
    "RealisticSensors.Core.RecycledArrays.Owners.PayloadGivesOnceAtLastRef", TestFlags)

bool FRSRecycledOwnersPayloadTest::RunTest(const FString& Parameters)
{
    static constexpr int32 Colors = 65537;   // FColor, prime: just over MinKeptBytes
    static constexpr int32 Bytes8 = 262147;  // uint8, prime: just over MinKeptBytes
    auto Given = []() { return Recycled::GetKeyStats<FColor>(Colors).Gives + Recycled::GetKeyStats<FLinearColor>(Colors).Gives
        + Recycled::GetKeyStats<uint8>(Bytes8).Gives; };
    auto Kept = []() { return Recycled::GetKeyStats<FColor>(Colors).GivesKept + Recycled::GetKeyStats<FLinearColor>(Colors).GivesKept
        + Recycled::GetKeyStats<uint8>(Bytes8).GivesKept; };
    {
        FScopedRecycler Scope;
        TArray<FColor> Pixels = Recycled::Take<FColor>(Colors);
        const void* Buffer = Pixels.GetData();
        TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> SinkA = FSensorPayload::MakeLdr(MoveTemp(Pixels));
        TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> SinkB = SinkA;   // the second sink's reference
        TestTrue(TEXT("[LDR] the payload holds the array moved in"), SinkA->GetLdr().GetData() == Buffer);
        SinkA.Reset();
        TestEqual(TEXT("[LDR] nothing given while a sink still holds it"), Given(), int64(0));
        uint32 GaveOn = 0;
        Async(EAsyncExecution::Thread, [Last = MoveTemp(SinkB), &GaveOn]() mutable
        {
            Last.Reset();
            GaveOn = FPlatformTLS::GetCurrentThreadId();
        }).Wait();
        TestTrue(TEXT("[LDR] the last reference dropped on another thread"), GaveOn != 0 && GaveOn != FPlatformTLS::GetCurrentThreadId());
        TestEqual(TEXT("[LDR] the array given back once, then"), Kept(), int64(1));
        TestTrue(TEXT("[LDR] it is the payload's array"), Recycled::Take<FColor>(Colors).GetData() == Buffer);
    }
    {
        FScopedRecycler Scope;
        TArray<FLinearColor> Hdr = Recycled::Take<FLinearColor>(Colors);
        const void* Buffer = Hdr.GetData();
        FSensorPayload::MakeHdr(MoveTemp(Hdr));   // made and dropped
        TArray<uint8> Bytes = Recycled::Take<uint8>(Bytes8);
        const void* BytesBuffer = Bytes.GetData();
        FSensorPayload::MakeBinary(MoveTemp(Bytes));
        TestEqual(TEXT("[HDR, binary] each array given back once"), Kept(), int64(2));
        TestTrue(TEXT("[HDR] it is the payload's array"), Recycled::Take<FLinearColor>(Colors).GetData() == Buffer);
        TestTrue(TEXT("[binary] it is the payload's array"), Recycled::Take<uint8>(Bytes8).GetData() == BytesBuffer);
    }
    {
        FScopedRecycler Scope;
        const void* Buffer = nullptr;
        {
            const FSensorPayloadRef Deferred = FSensorPayload::MakeDeferredBinary([&Buffer]()
            {
                TArray<uint8> Produced = Recycled::Take<uint8>(Bytes8);
                Buffer = Produced.GetData();
                return Produced;
            });
            TestEqual(TEXT("precondition: the deferred bytes are produced on their first read"), Deferred->GetBinary().Num(),
                Bytes8);
        }
        TestEqual(TEXT("[deferred, produced] its bytes given back once"), Kept(), int64(1));
        TestTrue(TEXT("[deferred, produced] they are the produced bytes"), Recycled::Take<uint8>(Bytes8).GetData() == Buffer);
        const int64 GivesBefore = Given();
        FSensorPayload::MakeDeferredBinary([]() { return Recycled::Take<uint8>(Bytes8); });
        FSensorPayload::MakeText(FString::ChrN(Bytes8, TEXT('x')));
        TestEqual(TEXT("[deferred never produced, text] nothing given"), Given(), GivesBefore);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
