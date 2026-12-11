// DVSEvt2EncoderTests.cpp — Prophesee EVT2 encoder unit tests.
//
// The golden words below were produced by the reference encoder that the reader
// side actually uses: `encode_evt2_words` in RealisticSensorsForge
// (src/rsforge/dvs/io/codecs/prophesee_evt2.py). This file is the contract
// between the two repos. If a change here makes these fail, the C++ writer and
// the Python reader have diverged and captures will decode wrong — regenerate
// the vectors from the Python side rather than editing the expectations to pass.
//
// Verified 2026-07-31: DVSEvt2::Encode was diffed against the Python encoder over
// four real capture frames (~380k events); output was byte-identical in every
// case. That check compiled the encoder outside UE, which is no longer possible —
// the header now uses UE's int64 (see below) and includes HAL/Platform.h. These
// golden vectors are what survives of it, so treat them as the live contract.
//
// Why UE types and not <cstdint>: int64_t and UE's int64 are the same TYPE on
// Windows (LLP64, both long long) but not on Linux (LP64, int64_t is long), and
// pointer parameters do not convert between them. An encoder typed in int64_t
// compiled clean on Windows and failed the Linux build with "cannot initialize a
// parameter of type 'const int64_t *' (aka 'const long *') with an lvalue of type
// 'const int64[5]' (aka 'const long long[5]')". UE's int64 is correct on both.

#include "Misc/AutomationTest.h"
#include "CameraSensors/DVS/DVSEvt2Encoder.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "CameraSensors/DVS/DVSTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsDvsEvt2GoldenTest,
    "RealisticSensors.DVS.Evt2.MatchesReferenceEncoder",
    TestFlags)
bool FRsDvsEvt2GoldenTest::RunTest(const FString& Parameters)
{
    // Exercises, in order: the mandatory leading TIME_HIGH, a second event reusing
    // the same high bits, two high-bit rollovers, both polarities, and the 11-bit
    // coordinate maximum (2047).
    const uint16 X[] = { 0,    1,    2047, 5,     640 };
    const uint16 Y[] = { 0,    2047, 3,    479,   7   };
    const int64  T[] = { 0,    1000, 64000, 64999, 128000 };  // nanoseconds
    const uint8  P[] = { 1,    0,    1,    0,     1   };

    const uint32 Expected[] = {
        0x80000000u, // TIME_HIGH 0
        0x10000000u, // CD_ON  tl=0  x=0    y=0
        0x00400FFFu, // CD_OFF tl=1  x=1    y=2047
        0x80000001u, // TIME_HIGH 1
        0x103FF803u, // CD_ON  tl=0  x=2047 y=3
        0x000029DFu, // CD_OFF tl=0  x=5    y=479   (64999ns floors to 64us, same TIME_HIGH)
        0x80000002u, // TIME_HIGH 2
        0x10140007u, // CD_ON  tl=0  x=640  y=7
    };

    uint32 Words[DVSEvt2::MaxWords(5)];
    const int32 NumWords = DVSEvt2::Encode(X, Y, T, P, 5, Words);

    TestEqual(TEXT("word count"), NumWords,
        static_cast<int32>(UE_ARRAY_COUNT(Expected)));

    for (int32 i = 0; i < static_cast<int32>(UE_ARRAY_COUNT(Expected)); ++i)
    {
        TestEqual(*FString::Printf(TEXT("word %d"), i), Words[i], Expected[i]);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsDvsEvt2EmptyTest,
    "RealisticSensors.DVS.Evt2.EmptyBatchWritesNothing",
    TestFlags)
bool FRsDvsEvt2EmptyTest::RunTest(const FString& Parameters)
{
    uint32 Words[4] = { 0xDEADBEEFu, 0, 0, 0 };
    TestEqual(TEXT("no events -> no words"),
        DVSEvt2::Encode(nullptr, nullptr, nullptr, nullptr, 0, Words), 0);
    TestEqual(TEXT("buffer untouched"), Words[0], 0xDEADBEEFu);

    // A null destination must be refused rather than written through.
    TestEqual(TEXT("null out buffer -> no words"),
        DVSEvt2::Encode(nullptr, nullptr, nullptr, nullptr, 3, nullptr), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsDvsEvt2TimeHighDedupTest,
    "RealisticSensors.DVS.Evt2.TimeHighEmittedOnlyOnChange",
    TestFlags)
bool FRsDvsEvt2TimeHighDedupTest::RunTest(const FString& Parameters)
{
    // 64 consecutive microseconds share one 28-bit high word, so the whole run
    // costs a single TIME_HIGH. This is the property that makes time-sorted input
    // encode at 4 bytes/event; losing it silently doubles every capture on disk.
    constexpr int32 N = 64;
    uint16 X[N], Y[N];
    int64  T[N];
    uint8  P[N];
    for (int32 i = 0; i < N; ++i)
    {
        X[i] = static_cast<uint16>(i);
        Y[i] = 1;
        T[i] = static_cast<int64>(i) * 1000; // i microseconds
        P[i] = static_cast<uint8>(i & 1);
    }

    uint32 Words[DVSEvt2::MaxWords(N)];
    const int32 NumWords = DVSEvt2::Encode(X, Y, T, P, N, Words);

    TestEqual(TEXT("one TIME_HIGH + one CD per event"),
        NumWords, N + 1);
    TestEqual(TEXT("leads with TIME_HIGH"), Words[0] >> 28, DVSEvt2::TagTimeHigh);
    for (int32 i = 1; i <= N; ++i)
    {
        const uint32 Tag = Words[i] >> 28;
        TestTrue(*FString::Printf(TEXT("word %d is a CD event"), i),
            Tag == DVSEvt2::TagCdOn || Tag == DVSEvt2::TagCdOff);
    }

    // One more microsecond crosses into the next high word and must re-emit.
    T[N - 1] = static_cast<int64>(N) * 1000;
    const int32 Crossed = DVSEvt2::Encode(X, Y, T, P, N, Words);
    TestEqual(TEXT("rollover adds a second TIME_HIGH"),
        Crossed, N + 2);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsDvsEvt2NsToUsFloorTest,
    "RealisticSensors.DVS.Evt2.NsToUsFloorsLikeReference",
    TestFlags)
bool FRsDvsEvt2NsToUsFloorTest::RunTest(const FString& Parameters)
{
    // Python's `//` floors; C++ `/` truncates toward zero. They agree only for
    // non-negative input, and sensor timestamps are non-negative — but the
    // encoder matches the reference across the sign boundary so that a future
    // change to the time base cannot introduce a silent one-microsecond skew.
    TestEqual(TEXT("0"),      static_cast<int32>(DVSEvt2::NsToUsFloor(0)),      0);
    TestEqual(TEXT("999"),    static_cast<int32>(DVSEvt2::NsToUsFloor(999)),    0);
    TestEqual(TEXT("1000"),   static_cast<int32>(DVSEvt2::NsToUsFloor(1000)),   1);
    TestEqual(TEXT("64999"),  static_cast<int32>(DVSEvt2::NsToUsFloor(64999)),  64);
    TestEqual(TEXT("-1"),     static_cast<int32>(DVSEvt2::NsToUsFloor(-1)),     -1);
    TestEqual(TEXT("-1000"),  static_cast<int32>(DVSEvt2::NsToUsFloor(-1000)),  -1);
    TestEqual(TEXT("-1001"),  static_cast<int32>(DVSEvt2::NsToUsFloor(-1001)),  -2);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsDvsEvt2SortsPixelOrderedBatchTest,
    "RealisticSensors.DVS.Evt2.SortsPixelOrderedBatch",
    TestFlags)
bool FRsDvsEvt2SortsPixelOrderedBatchTest::RunTest(const FString& Parameters)
{
    // The generator emits events grouped by pixel, so timestamps arrive interleaved.
    // This is the real input shape, not a contrived one.
    TArray<FDVSEvent> Events;
    Events.Add(FDVSEvent(1, 1, 64000,  1));
    Events.Add(FDVSEvent(1, 2, 0,      0));
    Events.Add(FDVSEvent(2, 1, 128000, 1));
    Events.Add(FDVSEvent(2, 2, 1000,   0));

    // Golden bytes from the reference encoder fed the SAME events in timestamp order.
    const uint32 Expected[] = {
        0x80000000u, 0x00000802u, 0x00401002u,
        0x80000001u, 0x10000801u,
        0x80000002u, 0x10001001u,
    };

    const TArray<uint8> Data = UDVSSensor::EncodeEventsToEvt2(Events);

    TestEqual(TEXT("byte count"), Data.Num(),
        static_cast<int32>(UE_ARRAY_COUNT(Expected) * DVSEvt2::BytesPerWord));

    // Encoding the batch WITHOUT sorting costs 32 bytes instead of 28. If this test
    // starts seeing 32, the StableSort was dropped and every capture silently grew.
    TestTrue(TEXT("sorted encoding is shorter than unsorted would be"), Data.Num() < 32);

    const uint32* Actual = reinterpret_cast<const uint32*>(Data.GetData());
    for (int32 i = 0; i < static_cast<int32>(UE_ARRAY_COUNT(Expected)); ++i)
    {
        TestEqual(*FString::Printf(TEXT("word %d"), i), Actual[i], Expected[i]);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsDvsEvt2EmptyBatchTest,
    "RealisticSensors.DVS.Evt2.EmptyBatchProducesNoBytes",
    TestFlags)
bool FRsDvsEvt2EmptyBatchTest::RunTest(const FString& Parameters)
{
    TestEqual(TEXT("empty batch -> empty buffer"),
        UDVSSensor::EncodeEventsToEvt2(TArray<FDVSEvent>()).Num(), 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
