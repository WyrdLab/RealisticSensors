// RS::RecycledArrays (Core/RecycledArrays.h), the bounded store of whole-picture arrays a frame is done with: what it
// keeps, what it hands out, and that it can only change speed, never what a taker sees beyond "uninitialized".
//
//   Core.RecycledArrays.GivenIsTakenNext
//       An array given is the array taken next for its type and count (the same buffer), with exactly that many
//       elements, and the counters say one take of two was reused.
//   Core.RecycledArrays.OtherCountOrTypeIsAnother
//       A kept array is not handed to a take of another count, nor of another type of the same byte size.
//   Core.RecycledArrays.BelowThresholdNotKept
//       An array of fewer than MinKeptBytes is freed, not kept, and its count is not registered.
//   Core.RecycledArrays.UnaskedCountNotKept
//       An array of a count no take has asked for (a variable-size file's bytes) is freed, not kept.
//   Core.RecycledArrays.BoundsHold
//       MaxIdlePerCount + 3 arrays of one count given: MaxIdlePerCount kept, 3 freed. 40 MiB arrays given until
//       MaxIdleBytes: as many kept as fit, the rest freed; the idle bytes never pass the bound.
//   Core.RecycledArrays.TakenHasExactlyNum
//       A take has exactly Num elements (a new one and a kept one); 0 or less gives an empty array. TakeInto keeps an
//       array that already has Num elements, and gives back one that has another count.
//   Core.RecycledArrays.PoisonFillsWhatItKeeps
//       With rs.Debug.PoisonRecycledArrays 1 a kept array comes back all poison bytes; with it 0, as its last user
//       left it.
//   Core.RecycledArrays.ConcurrentNoLossNoDuplicate
//       Eight threads take, tag every element with their own tag, read it back and give, 300 times each, over three
//       counts: no array is held by two takers at once (no tag overwritten, no buffer taken twice), every give is
//       kept or freed, and the idle set is what was kept and not taken again, every buffer in it distinct.
//   Core.RecycledArrays.ShutdownEmptiesAndStartupRearms
//       Shutdown frees every idle array; a give after it is safe and frees; a take after it allocates. Startup
//       zeroes the counters and keeps again.
//   Core.RecycledArrays.OtherSizesMakeRoom
//       MaxIdleBytes filled with idle arrays of one size (A, a session before), then another size (B) taken and
//       given again and again: B's gives are kept and its takes after the first served by reuse, A's idle bytes
//       fall (evicted), and the idle bytes never pass the bound.
//   Core.RecycledArrays.LeastRecentlyTakenGoesFirst
//       Two sizes idle (C, A) and a give of a third that does not fit beside them: the size taken less recently
//       loses arrays, the other none; and the same with the two taken in the other order.
//   Core.RecycledArrays.TooBigEvenAloneIsFreed
//       A give that would pass MaxIdleBytes with its own size's idle arrays alone is freed and counted so, and no
//       other size's arrays are evicted for it.
//   Core.RecycledArrays.WorldEndEmpties
//       A game world's end (USensorWorldSubsystem::Deinitialize) frees the idle arrays and forgets their sizes;
//       the recycler stays open.
//   Core.RecycledArrays.PoisonLeavesEvidence
//       With rs.Debug.PoisonRecycledArrays 1, "RecycledArrays: poison is on; ..." is logged once, at the first
//       poisoned keep, and "RecycledArrays: a take was served by a poisoned array (FColor, <count> elements)" once,
//       at the first take that reuses one; nothing with the poison off; once each again after a Startup.
//
// WHAT IS DRIVEN
// The recycler's exported functions, as the plugin calls them. Each test resets the recycler and sets the console
// variable at its start, and resets it and puts the variable back at its end (RealisticSensorsTests::FScopedRecycler):
// one process runs every test. Counts are odd primes no sensor makes, read per key (the NOTE below).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Core.RecycledArrays;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestJudgesOwnLogLines.h"
#include "../TestRecycledArrays.h"
#include "../TestWorldHelpers.h"
#include "Async/Async.h"
#include "HAL/CriticalSection.h"
#include "Misc/ScopeLock.h"

#include <atomic>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FScopedRecycler;
    namespace Recycled = RS::RecycledArrays;

    // NOTE: the store is process-wide, and a payload of MinKeptBytes or more released by another thread (a test
    // before this one, its frames finishing) gives an array to it. So these tests use odd, prime element counts that
    // no sensor's raster makes, and read their own key's state (FKeyStats); where a total is the subject, the
    // assertion holds whatever else is idle, or a NOTE says why it cannot.

    /** An FColor count just over MinKeptBytes, prime. */
    constexpr int32 KeptColors = 65537;
    /** Another, prime. */
    constexpr int32 OtherColors = 65539;
    /** An FColor count just under MinKeptBytes, prime. */
    constexpr int32 SmallColors = 65521;
    static_assert(static_cast<int64>(KeptColors) * sizeof(FColor) >= Recycled::MinKeptBytes, "kept");
    static_assert(static_cast<int64>(SmallColors) * sizeof(FColor) < Recycled::MinKeptBytes, "not kept");

    FString StatsText(const Recycled::FStats& S)
    {
        return FString::Printf(TEXT("takes %lld (reused %lld), gives %lld (kept %lld, freed %lld), idle %d (%lld bytes)"),
            S.Takes, S.TakesReused, S.Gives, S.GivesKept, S.GivesFreed, S.IdleArrays, S.IdleBytes);
    }

    FString KeyText(const Recycled::FKeyStats& K)
    {
        return FString::Printf(TEXT("registered %d, takes %lld (reused %lld), gives %lld (kept %lld, freed %lld), evicted %lld, idle %d (%lld bytes)"),
            K.bRegistered ? 1 : 0, K.Takes, K.TakesReused, K.Gives, K.GivesKept, K.GivesFreed, K.IdleEvicted, K.IdleArrays,
            K.IdleBytes);
    }

    using RealisticSensorsTests::PreloadRecycler;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledGivenIsTakenNextTest,
    "RealisticSensors.Core.RecycledArrays.GivenIsTakenNext", TestFlags)

bool FRSRecycledGivenIsTakenNextTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    TArray<FColor> A = Recycled::Take<FColor>(KeptColors);
    const FColor* Buffer = A.GetData();
    TestEqual(TEXT("a take has exactly Num elements"), A.Num(), KeptColors);
    Recycled::Give(MoveTemp(A));
    TestEqual(TEXT("a give leaves the array empty"), A.Num(), 0);
    TestEqual(TEXT("one idle array of its type and count"), Recycled::GetKeyStats<FColor>(KeptColors).IdleArrays, 1);

    const TArray<FColor> B = Recycled::Take<FColor>(KeptColors);
    TestTrue(TEXT("the array taken next is the array given (the same buffer)"), B.GetData() == Buffer);
    TestEqual(TEXT("with exactly Num elements"), B.Num(), KeptColors);
    const Recycled::FKeyStats K = Recycled::GetKeyStats<FColor>(KeptColors);
    TestTrue(FString::Printf(TEXT("counters: two takes, one reused, one give kept, none idle (%s)"), *KeyText(K)),
        K.Takes == 2 && K.TakesReused == 1 && K.Gives == 1 && K.GivesKept == 1 && K.GivesFreed == 0 && K.IdleArrays == 0
        && K.IdleBytes == 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledOtherCountOrTypeTest,
    "RealisticSensors.Core.RecycledArrays.OtherCountOrTypeIsAnother", TestFlags)

bool FRSRecycledOtherCountOrTypeTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    TArray<FColor> A = Recycled::Take<FColor>(KeptColors);
    const void* Buffer = A.GetData();
    Recycled::Give(MoveTemp(A));

    const TArray<FColor> B = Recycled::Take<FColor>(OtherColors);
    // The kept array is idle (not freed), so no allocation can hand its buffer out: equal would mean it was taken.
    TestTrue(TEXT("another count gets another array"), B.GetData() != Buffer);
    const TArray<uint32> C = Recycled::Take<uint32>(KeptColors);   // the same byte size
    TestTrue(TEXT("another type of the same byte size gets another array"), static_cast<const void*>(C.GetData()) != Buffer);
    const Recycled::FKeyStats K = Recycled::GetKeyStats<FColor>(KeptColors);
    TestTrue(FString::Printf(TEXT("neither was served by the kept array, which is still idle (%s)"), *KeyText(K)),
        K.TakesReused == 0 && K.IdleArrays == 1);
    const TArray<FColor> D = Recycled::Take<FColor>(KeptColors);
    TestTrue(TEXT("and goes to a take of its own type and count"), D.GetData() == Buffer);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledBelowThresholdTest,
    "RealisticSensors.Core.RecycledArrays.BelowThresholdNotKept", TestFlags)

bool FRSRecycledBelowThresholdTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    const int32 Small = static_cast<int32>(Recycled::MinKeptBytes) - 1;
    TArray<uint8> A = Recycled::Take<uint8>(Small);
    TestEqual(TEXT("a small take has exactly Num elements"), A.Num(), Small);
    Recycled::Give(MoveTemp(A));
    Recycled::Give(Recycled::Take<FColor>(SmallColors));
    const Recycled::FKeyStats K8 = Recycled::GetKeyStats<uint8>(Small);
    const Recycled::FKeyStats KColor = Recycled::GetKeyStats<FColor>(SmallColors);
    TestTrue(FString::Printf(TEXT("nothing kept, nothing registered (%s; %s)"), *KeyText(K8), *KeyText(KColor)),
        !K8.bRegistered && !KColor.bRegistered);
    // NOTE: exactly MinKeptBytes is the subject here, so this count is a raster's (128x128 FLinearColor): no sensor
    // of the testbed's rigs makes it.
    constexpr int32 AtThreshold = static_cast<int32>(Recycled::MinKeptBytes / sizeof(FLinearColor));
    Recycled::Give(Recycled::Take<FLinearColor>(AtThreshold));
    TestEqual(TEXT("at MinKeptBytes the array is kept"), Recycled::GetKeyStats<FLinearColor>(AtThreshold).IdleArrays, 1);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledUnaskedCountTest,
    "RealisticSensors.Core.RecycledArrays.UnaskedCountNotKept", TestFlags)

bool FRSRecycledUnaskedCountTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    constexpr int32 Unasked = 786449;   // uint8, prime: about 3 x MinKeptBytes
    TArray<uint8> Bytes;
    Bytes.SetNumUninitialized(Unasked);   // made by its owner, never taken
    const int64 FreedBefore = Recycled::GetStats().GivesFreed;
    Recycled::Give(MoveTemp(Bytes));
    const Recycled::FKeyStats K = Recycled::GetKeyStats<uint8>(Unasked);
    TestTrue(FString::Printf(TEXT("a count no take asked for is not kept, nor registered (%s)"), *KeyText(K)),
        !K.bRegistered && K.IdleArrays == 0);
    // Another thread's gives only add to the total.
    TestTrue(TEXT("and counted as freed"), Recycled::GetStats().GivesFreed >= FreedBefore + 1);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledBoundsTest,
    "RealisticSensors.Core.RecycledArrays.BoundsHold", TestFlags)

bool FRSRecycledBoundsTest::RunTest(const FString& Parameters)
{
    {
        FScopedRecycler Scope;
        const int32 Surplus = 3;
        TArray<TArray<FColor>> Arrays;
        for (int32 i = 0; i < Recycled::MaxIdlePerCount + Surplus; ++i) { Arrays.Add(Recycled::Take<FColor>(KeptColors)); }
        for (TArray<FColor>& A : Arrays) { Recycled::Give(MoveTemp(A)); }
        const Recycled::FKeyStats K = Recycled::GetKeyStats<FColor>(KeptColors);
        TestTrue(FString::Printf(TEXT("[one count] MaxIdlePerCount kept, the surplus freed (%s)"), *KeyText(K)),
            K.IdleArrays == Recycled::MaxIdlePerCount && K.GivesKept == Recycled::MaxIdlePerCount && K.GivesFreed == Surplus);
    }
    {
        FScopedRecycler Scope;
        constexpr int32 Big = 41943049;   // uint8, prime: about 40 MiB
        TArray<TArray<uint8>> Arrays;
        for (int32 i = 0; i < 8; ++i) { Arrays.Add(Recycled::Take<uint8>(Big)); }
        const int64 Each = static_cast<int64>(Arrays[0].GetAllocatedSize());
        const int64 Fit = Recycled::MaxIdleBytes / Each;
        TestTrue(TEXT("precondition: the bytes bound is reached before the count bound"), Fit < 8 && Fit < Recycled::MaxIdlePerCount);
        for (TArray<uint8>& A : Arrays) { Recycled::Give(MoveTemp(A)); }
        // Other keys' idle arrays would be evicted to make room for these (OtherSizesMakeRoom), so the count kept is
        // what fits MaxIdleBytes with this key's own arrays alone, whatever else is idle.
        const Recycled::FKeyStats K = Recycled::GetKeyStats<uint8>(Big);
        TestTrue(FString::Printf(TEXT("[bytes] as many kept as fit in MaxIdleBytes (%lld of %lld bytes each), the rest freed (%s)"),
            Fit, Each, *KeyText(K)), K.GivesKept == Fit && K.GivesFreed == 8 - Fit && K.IdleArrays == Fit && K.IdleBytes == Fit * Each);
        TestTrue(TEXT("[bytes] the idle bytes never pass the bound"), Recycled::GetStats().IdleBytes <= Recycled::MaxIdleBytes);
        // A small array is still kept beside them while it fits the bound (240 MiB + 256 KiB of 256 MiB).
        TArray<FColor> Small = Recycled::Take<FColor>(KeptColors);
        const bool bFits = K.IdleBytes + static_cast<int64>(Small.GetAllocatedSize()) <= Recycled::MaxIdleBytes;
        Recycled::Give(MoveTemp(Small));
        TestTrue(TEXT("[bytes] precondition: the small array fits"), bFits);
        TestEqual(TEXT("[bytes] another count is still kept while it fits"), Recycled::GetKeyStats<FColor>(KeptColors).IdleArrays, 1);
        TestEqual(TEXT("[bytes] and evicts none of them"), Recycled::GetKeyStats<uint8>(Big).IdleArrays, static_cast<int32>(Fit));
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledExactlyNumTest,
    "RealisticSensors.Core.RecycledArrays.TakenHasExactlyNum", TestFlags)

bool FRSRecycledExactlyNumTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    TestEqual(TEXT("a take of 0 is empty"), Recycled::Take<FLinearColor>(0).Num(), 0);
    TestEqual(TEXT("a take of -5 is empty"), Recycled::Take<float>(-5).Num(), 0);
    constexpr int32 N = 65551;   // prime
    TArray<float> New = Recycled::Take<float>(N);
    TestEqual(TEXT("a new take has exactly Num elements"), New.Num(), N);
    Recycled::Give(MoveTemp(New));
    const TArray<float> Kept = Recycled::Take<float>(N);
    TestEqual(TEXT("a kept take has exactly Num elements"), Kept.Num(), N);
    TestEqual(TEXT("(it was the kept one)"), Recycled::GetKeyStats<float>(N).TakesReused, int64(1));

    // TakeInto: an owner's own array whose buffer holds Num elements is kept, contents included (as
    // SetNumUninitialized kept it); a smaller one is given back and replaced.
    TArray<FLinearColor> Own;
    Own.Init(FLinearColor(1.0f, 2.0f, 3.0f, 4.0f), N);
    const FLinearColor* OwnBuffer = Own.GetData();
    Recycled::TakeInto(Own, N);
    TestTrue(TEXT("TakeInto keeps an array that has Num elements, as it is"), Own.GetData() == OwnBuffer && Own.Num() == N
        && Own[N - 1] == FLinearColor(1.0f, 2.0f, 3.0f, 4.0f));
    Own.Reset();
    Recycled::TakeInto(Own, N);
    TestTrue(TEXT("and one emptied whose buffer still holds Num elements, sized"), Own.GetData() == OwnBuffer && Own.Num() == N);
    const int64 TakesBefore = Recycled::GetKeyStats<FLinearColor>(N).Takes;
    Recycled::Give(Recycled::Take<FLinearColor>(N));   // registers N, leaves one idle
    Recycled::Take<FLinearColor>(N);                   // and none
    TArray<FLinearColor> Small = Recycled::Take<FLinearColor>(N);
    const FLinearColor* SmallBuffer = Small.GetData();
    Recycled::TakeInto(Small, 4 * N);
    TestEqual(TEXT("TakeInto of more than its buffer holds: exactly Num elements"), Small.Num(), 4 * N);
    TestEqual(TEXT("from a take"), Recycled::GetKeyStats<FLinearColor>(4 * N).Takes, int64(1));
    TestEqual(TEXT("(three takes of the old count)"), Recycled::GetKeyStats<FLinearColor>(N).Takes, TakesBefore + 3);
    TestEqual(TEXT("and the old array was given back"), Recycled::GetKeyStats<FLinearColor>(N).IdleArrays, 1);
    const TArray<FLinearColor> Back = Recycled::Take<FLinearColor>(N);
    TestTrue(TEXT("(it is the old array)"), Back.GetData() == SmallBuffer);
    Recycled::TakeInto(Small, 0);
    TestEqual(TEXT("TakeInto of 0 leaves it empty"), Small.Num(), 0);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledPoisonTest,
    "RealisticSensors.Core.RecycledArrays.PoisonFillsWhatItKeeps", TestFlags)

bool FRSRecycledPoisonTest::RunTest(const FString& Parameters)
{
    // Each half sets the value it needs (FScopedRecycler sets it at code priority, 1 or 0) and puts the previous one
    // back when it ends: a run with the variable set at launch gets a "no poison" half with none.
    {
        FScopedRecycler Scope(/*bPoison*/ true);
        if (!TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays exists and is 1"), Scope.bPoisonFound)) { return false; }
        TArray<FColor> A = Recycled::Take<FColor>(KeptColors);
        for (FColor& C : A) { C = FColor(1, 2, 3, 4); }
        Recycled::Give(MoveTemp(A));
        const TArray<FColor> B = Recycled::Take<FColor>(KeptColors);
        TestEqual(TEXT("[poison] the kept array was taken"), Recycled::GetKeyStats<FColor>(KeptColors).TakesReused, int64(1));
        TestTrue(TEXT("[poison] every byte of a kept array is the poison byte"), RealisticSensorsTests::IsAllPoison(B));
    }
    {
        FScopedRecycler Scope(/*bPoison*/ false);
        if (!TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays is 0"), Scope.bPoisonFound)) { return false; }
        TArray<FColor> A = Recycled::Take<FColor>(KeptColors);
        for (FColor& C : A) { C = FColor(1, 2, 3, 4); }
        Recycled::Give(MoveTemp(A));
        const TArray<FColor> B = Recycled::Take<FColor>(KeptColors);
        TestEqual(TEXT("[no poison] the kept array was taken"), Recycled::GetKeyStats<FColor>(KeptColors).TakesReused, int64(1));
        bool bAsLeft = B.Num() == KeptColors;
        for (const FColor& C : B) { bAsLeft &= C == FColor(1, 2, 3, 4); }
        TestTrue(TEXT("[no poison] a kept array holds what its last user left"), bAsLeft);
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledConcurrentTest,
    "RealisticSensors.Core.RecycledArrays.ConcurrentNoLossNoDuplicate", TestFlags)

bool FRSRecycledConcurrentTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    constexpr int32 Threads = 8;
    constexpr int32 Rounds = 300;
    const int32 Counts[] = { KeptColors, OtherColors, 131101 };

    FCriticalSection InUseLock;
    TSet<const void*> InUse;
    std::atomic<int32> Duplicates{0};
    std::atomic<int32> Overwritten{0};
    std::atomic<int32> WrongNum{0};

    TArray<TFuture<void>> Workers;
    for (int32 t = 0; t < Threads; ++t)
    {
        Workers.Add(Async(EAsyncExecution::Thread, [&, t]()
        {
            for (int32 r = 0; r < Rounds; ++r)
            {
                const int32 Num = Counts[(t + r) % UE_ARRAY_COUNT(Counts)];
                TArray<FColor> A = Recycled::Take<FColor>(Num);
                WrongNum += A.Num() != Num ? 1 : 0;
                {
                    FScopeLock Guard(&InUseLock);
                    bool bAlready = false;
                    InUse.Add(A.GetData(), &bAlready);
                    Duplicates += bAlready ? 1 : 0;
                }
                const FColor Tag(static_cast<uint8>(t + 1), static_cast<uint8>(r & 0xFF), static_cast<uint8>(r >> 8), 0xEE);
                for (FColor& C : A) { C = Tag; }
                FPlatformProcess::YieldThread();
                for (const FColor& C : A)
                {
                    if (C != Tag) { ++Overwritten; break; }
                }
                {
                    FScopeLock Guard(&InUseLock);
                    InUse.Remove(A.GetData());
                }
                Recycled::Give(MoveTemp(A));
            }
        }));
    }
    for (TFuture<void>& W : Workers) { W.Wait(); }

    TestEqual(TEXT("no buffer held by two takers at once"), Duplicates.load(), 0);
    TestEqual(TEXT("no taker's tag overwritten while it held the array"), Overwritten.load(), 0);
    TestEqual(TEXT("every take had exactly Num elements"), WrongNum.load(), 0);
    Recycled::FKeyStats S;   // the three keys' counters summed
    for (const int32 Num : Counts)
    {
        const Recycled::FKeyStats K = Recycled::GetKeyStats<FColor>(Num);
        S.Takes += K.Takes;
        S.TakesReused += K.TakesReused;
        S.Gives += K.Gives;
        S.GivesKept += K.GivesKept;
        S.GivesFreed += K.GivesFreed;
        S.IdleEvicted += K.IdleEvicted;
        S.IdleArrays += K.IdleArrays;
    }
    TestTrue(FString::Printf(TEXT("every take and give counted, every give kept or freed (%s)"), *KeyText(S)),
        S.Takes == Threads * Rounds && S.Gives == Threads * Rounds && S.GivesKept + S.GivesFreed == S.Gives);
    TestTrue(FString::Printf(TEXT("nothing lost: the idle set is what was kept and not taken again (%s)"), *KeyText(S)),
        S.IdleArrays == S.GivesKept - S.TakesReused - S.IdleEvicted
        && S.IdleArrays <= static_cast<int32>(UE_ARRAY_COUNT(Counts)) * Recycled::MaxIdlePerCount);
    TestTrue(TEXT("reuse happened (else this test proves nothing)"), S.TakesReused > 0);

    // Nothing duplicated: every idle array is its own buffer.
    TSet<const void*> Idle;
    int32 Taken = 0;
    for (const int32 Num : Counts)
    {
        for (;;)
        {
            const int64 Before = Recycled::GetKeyStats<FColor>(Num).TakesReused;
            TArray<FColor> A = Recycled::Take<FColor>(Num);
            if (Recycled::GetKeyStats<FColor>(Num).TakesReused == Before) { break; }
            bool bAlready = false;
            Idle.Add(A.GetData(), &bAlready);
            TestFalse(TEXT("an idle buffer appears once"), bAlready);
            ++Taken;   // and A is freed: kept arrays are taken until none is left
        }
    }
    TestEqual(TEXT("as many idle buffers as idle arrays"), Taken, S.IdleArrays);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledShutdownTest,
    "RealisticSensors.Core.RecycledArrays.ShutdownEmptiesAndStartupRearms", TestFlags)

bool FRSRecycledShutdownTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    Recycled::Give(Recycled::Take<FColor>(KeptColors));
    TestEqual(TEXT("precondition: one idle array"), Recycled::GetKeyStats<FColor>(KeptColors).IdleArrays, 1);

    Recycled::Shutdown();
    // The totals are immune here: a closed store keeps nothing, whoever gives.
    Recycled::FStats S = Recycled::GetStats();
    TestTrue(FString::Printf(TEXT("shutdown frees every idle array (%s)"), *StatsText(S)), S.IdleArrays == 0 && S.IdleBytes == 0);
    TArray<FColor> After = Recycled::Take<FColor>(KeptColors);
    TestEqual(TEXT("a take after shutdown allocates, with exactly Num elements"), After.Num(), KeptColors);
    TestFalse(TEXT("and registers nothing"), Recycled::GetKeyStats<FColor>(KeptColors).bRegistered);
    const int64 FreedBefore = Recycled::GetStats().GivesFreed;
    Recycled::Give(MoveTemp(After));
    S = Recycled::GetStats();
    TestTrue(FString::Printf(TEXT("a give after shutdown is safe and frees (%s)"), *StatsText(S)),
        S.IdleArrays == 0 && S.GivesFreed >= FreedBefore + 1);
    Recycled::Shutdown();   // twice is safe

    Recycled::Startup();
    // NOTE: the totals' zeroing is the subject, and only a read right after Startup sees it: a whole-picture take or
    // give by another thread between the two calls would count. No key-level reading can stand in for it.
    S = Recycled::GetStats();
    TestTrue(FString::Printf(TEXT("startup zeroes the counters (%s)"), *StatsText(S)),
        S.Takes == 0 && S.TakesReused == 0 && S.Gives == 0 && S.GivesKept == 0 && S.GivesFreed == 0 && S.IdleArrays == 0);
    TArray<FColor> A = Recycled::Take<FColor>(KeptColors);
    const FColor* Buffer = A.GetData();
    Recycled::Give(MoveTemp(A));
    TestTrue(TEXT("after startup a given array is taken again"), Recycled::Take<FColor>(KeptColors).GetData() == Buffer);
    return true;
}

// ----------------------------------------------------------------------------
// Sizes nobody takes any more do not block the recycler. NOTE: every count below is odd and prime (no sensor's
// raster makes it), so another thread's arrays never share a key with these tests', and the tests read their own
// keys' state (FKeyStats). The one total read, the idle bytes against MaxIdleBytes, holds whatever else is idle.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledOtherSizesMakeRoomTest,
    "RealisticSensors.Core.RecycledArrays.OtherSizesMakeRoom", TestFlags)

bool FRSRecycledOtherSizesMakeRoomTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    constexpr int32 A = 17825803;   // uint8, about 17 MiB: 15 fill MaxIdleBytes (a session before, at its size)
    constexpr int32 B = 1048583;    // FColor, about 4 MiB (the session after, at another size)
    constexpr int32 Rounds = 6;
    PreloadRecycler<uint8>(A, Recycled::MaxIdlePerCount);
    const Recycled::FKeyStats AFull = Recycled::GetKeyStats<uint8>(A);
    bool bBoundHeld = Recycled::GetStats().IdleBytes <= Recycled::MaxIdleBytes;
    for (int32 r = 0; r < Rounds; ++r)
    {
        TArray<FColor> Array = Recycled::Take<FColor>(B);
        if (r == 0)
        {
            TestTrue(FString::Printf(TEXT("precondition: A's idle arrays leave no room for one of B (A: %s)"), *KeyText(AFull)),
                AFull.IdleBytes + static_cast<int64>(Array.GetAllocatedSize()) > Recycled::MaxIdleBytes);
        }
        Recycled::Give(MoveTemp(Array));
        bBoundHeld &= Recycled::GetStats().IdleBytes <= Recycled::MaxIdleBytes;
    }
    const Recycled::FKeyStats AAfter = Recycled::GetKeyStats<uint8>(A);
    const Recycled::FKeyStats BAfter = Recycled::GetKeyStats<FColor>(B);
    TestTrue(FString::Printf(TEXT("B's gives are kept (%s)"), *KeyText(BAfter)), BAfter.GivesKept == Rounds && BAfter.GivesFreed == 0);
    TestEqual(TEXT("B's takes after the first are served by reuse"), BAfter.TakesReused, int64(Rounds - 1));
    TestTrue(FString::Printf(TEXT("A's idle bytes fall, its arrays evicted (before: %s; after: %s)"), *KeyText(AFull), *KeyText(AAfter)),
        AAfter.IdleBytes < AFull.IdleBytes && AAfter.IdleEvicted > 0);
    TestTrue(TEXT("the idle bytes never passed MaxIdleBytes"), bBoundHeld);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledLeastRecentlyTakenTest,
    "RealisticSensors.Core.RecycledArrays.LeastRecentlyTakenGoesFirst", TestFlags)

bool FRSRecycledLeastRecentlyTakenTest::RunTest(const FString& Parameters)
{
    constexpr int32 C = 2621447;   // uint32, about 10 MiB
    constexpr int32 A = 2622443;   // float, about 10 MiB
    constexpr int32 D = 1310723;   // FLinearColor, about 20 MiB
    constexpr int32 Each = 12;     // 2 x 12 x 10 MiB = 240 MiB idle: a 20 MiB give does not fit beside them
    for (const bool bCFirst : { true, false })
    {
        const TCHAR* Half = bCFirst ? TEXT("C taken before A") : TEXT("A taken before C");
        FScopedRecycler Scope;
        if (bCFirst)
        {
            PreloadRecycler<uint32>(C, Each);
            PreloadRecycler<float>(A, Each);
        }
        else
        {
            PreloadRecycler<float>(A, Each);
            PreloadRecycler<uint32>(C, Each);
        }
        const Recycled::FKeyStats C0 = Recycled::GetKeyStats<uint32>(C);
        const Recycled::FKeyStats A0 = Recycled::GetKeyStats<float>(A);
        // NOTE: eviction reads every key, so an unrelated key idle here and taken before both would go first. The
        // test cannot be immune to that; it says so instead of failing on the order.
        if (!TestTrue(FString::Printf(TEXT("[%s] precondition: the idle set is C's and A's arrays only, all kept (%s)"), Half,
            *StatsText(Recycled::GetStats())), C0.IdleArrays == Each && A0.IdleArrays == Each
            && Recycled::GetStats().IdleArrays == 2 * Each))
        {
            return false;
        }
        TArray<FLinearColor> Third = Recycled::Take<FLinearColor>(D);
        TestTrue(FString::Printf(TEXT("[%s] precondition: the third size does not fit beside them"), Half),
            Recycled::GetStats().IdleBytes + static_cast<int64>(Third.GetAllocatedSize()) > Recycled::MaxIdleBytes);
        Recycled::Give(MoveTemp(Third));
        const Recycled::FKeyStats C1 = Recycled::GetKeyStats<uint32>(C);
        const Recycled::FKeyStats A1 = Recycled::GetKeyStats<float>(A);
        TestEqual(FString::Printf(TEXT("[%s] the third size's give is kept"), Half), Recycled::GetKeyStats<FLinearColor>(D).GivesKept, int64(1));
        const Recycled::FKeyStats& Older0 = bCFirst ? C0 : A0;
        const Recycled::FKeyStats& Older1 = bCFirst ? C1 : A1;
        const Recycled::FKeyStats& Newer1 = bCFirst ? A1 : C1;
        TestTrue(FString::Printf(TEXT("[%s] the size taken less recently loses arrays (%s)"), Half, *KeyText(Older1)),
            Older1.IdleArrays < Older0.IdleArrays && Older1.IdleEvicted == Older0.IdleArrays - Older1.IdleArrays);
        TestTrue(FString::Printf(TEXT("[%s] the size taken more recently loses none (%s)"), Half, *KeyText(Newer1)),
            Newer1.IdleArrays == Each && Newer1.IdleEvicted == 0);
        TestTrue(FString::Printf(TEXT("[%s] the idle bytes within MaxIdleBytes"), Half), Recycled::GetStats().IdleBytes <= Recycled::MaxIdleBytes);
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledTooBigEvenAloneTest,
    "RealisticSensors.Core.RecycledArrays.TooBigEvenAloneIsFreed", TestFlags)

bool FRSRecycledTooBigEvenAloneTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    constexpr int32 Other = 2621447;   // FColor, about 10 MiB
    constexpr int32 Big = 94371863;    // uint8, about 90 MiB: two fit MaxIdleBytes, a third does not even alone
    PreloadRecycler<FColor>(Other, 4);
    const Recycled::FKeyStats Other0 = Recycled::GetKeyStats<FColor>(Other);
    TArray<TArray<uint8>> Bigs;
    for (int32 i = 0; i < 3; ++i) { Bigs.Add(Recycled::Take<uint8>(Big)); }
    Recycled::Give(MoveTemp(Bigs[0]));
    Recycled::Give(MoveTemp(Bigs[1]));
    const Recycled::FKeyStats Big0 = Recycled::GetKeyStats<uint8>(Big);
    TestTrue(FString::Printf(TEXT("precondition: two kept, and a third would pass MaxIdleBytes with them alone (%s)"), *KeyText(Big0)),
        Big0.IdleArrays == 2 && Big0.IdleBytes + static_cast<int64>(Bigs[2].GetAllocatedSize()) > Recycled::MaxIdleBytes);
    Recycled::Give(MoveTemp(Bigs[2]));
    const Recycled::FKeyStats Big1 = Recycled::GetKeyStats<uint8>(Big);
    const Recycled::FKeyStats Other1 = Recycled::GetKeyStats<FColor>(Other);
    TestTrue(FString::Printf(TEXT("the third is freed and counted so (%s)"), *KeyText(Big1)),
        Big1.Gives == 3 && Big1.GivesKept == 2 && Big1.GivesFreed == 1 && Big1.IdleArrays == 2);
    TestTrue(FString::Printf(TEXT("no other size's arrays were evicted for it (%s)"), *KeyText(Other1)),
        Other1.IdleArrays == Other0.IdleArrays && Other1.IdleArrays == 4 && Other1.IdleEvicted == 0);
    TestTrue(TEXT("the idle bytes within MaxIdleBytes"), Recycled::GetStats().IdleBytes <= Recycled::MaxIdleBytes);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRecycledWorldEndEmptiesTest,
    "RealisticSensors.Core.RecycledArrays.WorldEndEmpties", TestFlags)

bool FRSRecycledWorldEndEmptiesTest::RunTest(const FString& Parameters)
{
    FScopedRecycler Scope;
    constexpr int32 Num = 196613;   // FColor, about 768 KiB
    {
        RealisticSensorsTests::FControllerFixture Fixture;
        if (!TestNotNull(TEXT("precondition: the game world has its USensorWorldSubsystem"),
            Fixture.World->GetSubsystem<USensorWorldSubsystem>()))
        {
            return false;
        }
        PreloadRecycler<FColor>(Num, 3);
        TestEqual(TEXT("precondition: three idle arrays while the world lives"), Recycled::GetKeyStats<FColor>(Num).IdleArrays, 3);
    }
    const Recycled::FKeyStats After = Recycled::GetKeyStats<FColor>(Num);
    TestTrue(FString::Printf(TEXT("the world's end freed them and forgot their size (%s)"), *KeyText(After)),
        !After.bRegistered && After.IdleArrays == 0);
    Recycled::Give(Recycled::Take<FColor>(Num));
    TestEqual(TEXT("the recycler is still open: a size taken again is kept"), Recycled::GetKeyStats<FColor>(Num).IdleArrays, 1);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSRecycledPoisonEvidenceTest, RealisticSensorsTests::FRSJudgesOwnLogLinesTest,
    "RealisticSensors.Core.RecycledArrays.PoisonLeavesEvidence", TestFlags)

bool FRSRecycledPoisonEvidenceTest::RunTest(const FString& Parameters)
{
    constexpr int32 Num = 131101;   // FColor, about 512 KiB
    // NOTE: the lines are at Log, which the automation framework does not capture (only Error, Warning and
    // Display: FAutomationTestOutputDevice::Serialize, AutomationTest.cpp), so they are counted here.
    RealisticSensorsTests::FTextCapture Kept(TEXT("RecycledArrays: poison is on; "));
    RealisticSensorsTests::FTextCapture Served(TEXT("RecycledArrays: a take was served by a poisoned array (FColor, 131101 elements)"));
    {
        FScopedRecycler Scope(/*bPoison*/ true);
        if (!TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays exists and is set"), Scope.bPoisonFound)) { return false; }
        TArray<FColor> A = Recycled::Take<FColor>(Num);
        TArray<FColor> B = Recycled::Take<FColor>(Num);
        TestEqual(TEXT("[poison] nothing said before a keep"), Kept.Num() + Served.Num(), 0);
        Recycled::Give(MoveTemp(A));
        Recycled::Give(MoveTemp(B));
        TestEqual(TEXT("[poison] two poisoned keeps: \"poison is on\" once"), Kept.Num(), 1);
        TestEqual(TEXT("[poison] no take served yet"), Served.Num(), 0);
        const TArray<FColor> C = Recycled::Take<FColor>(Num);
        const TArray<FColor> D = Recycled::Take<FColor>(Num);
        TestEqual(TEXT("[poison] precondition: both takes were served by the poisoned arrays"),
            Recycled::GetKeyStats<FColor>(Num).TakesReused, int64(2));
        TestEqual(TEXT("[poison] two takes served by poisoned arrays: \"a take was served by a poisoned array\" once"), Served.Num(), 1);
    }
    {
        FScopedRecycler Scope(/*bPoison*/ false);
        if (!TestTrue(TEXT("precondition: rs.Debug.PoisonRecycledArrays set to 0"), Scope.bPoisonFound)) { return false; }
        Recycled::Give(Recycled::Take<FColor>(Num));
        Recycled::Take<FColor>(Num);
        TestEqual(TEXT("[no poison] a keep and a reuse say nothing"), Recycled::GetKeyStats<FColor>(Num).TakesReused, int64(1));
        TestTrue(TEXT("[no poison] no new line"), Kept.Num() == 1 && Served.Num() == 1);
    }
    {
        FScopedRecycler Scope(/*bPoison*/ true);
        Recycled::Give(Recycled::Take<FColor>(Num));
        Recycled::Take<FColor>(Num);
        TestTrue(TEXT("[after a Startup] each line once again"), Kept.Num() == 2 && Served.Num() == 2);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
