// SensorFileEncoderTests.cpp — the bytes of the data files a rendered reference cannot pin, or
// pins only together with everything upstream of them (RS ADR-0040, "the reference itself").
//
// PURPOSE
// The second golden (the testbed's stages/scripts/golden_output.py --spec six_sensors) compares a rendered
// session's files byte for byte, except the two event encodings that carry a time in every
// record: a DVS2 `.dvs` file and a Prophesee EVT2 `.evt2` file differ between two runs because
// world time does. These tests are what holds THEIR bytes: a fixed batch of events with known
// timestamps goes through the encoder the export calls, and the result is compared with bytes
// written out here from the documented layout. The Middlebury `.flo` and KITTI `.bin` writers
// are in the rendered reference too; a format pin with a tiny fixed input is cheap and says which
// byte moved.
//
//   DVS.Dvs2.BytesMatchTheLayout              UDVSSensor::EncodeEventsToDvs2: 40-byte header and
//                                             13 bytes per event, in the order given
//   DVS.Dvs2.EmptyBatchIsHeaderOnly           no events: the header alone, count 0
//   DVS.Evt2.BytesAreLittleEndianWords        UDVSSensor::EncodeEventsToEvt2 on a batch in pixel
//                                             order with world-time-sized timestamps: the words
//                                             of the time-sorted batch as little-endian bytes
//   OpticalFlow.Flo.BytesMatchTheFormat       UOpticalFlowSensor::EncodeFlo: "PIEH", width,
//                                             height, (dx, dy) float pairs row-major
//   LiDAR.KittiBin.BytesMatchTheFormat        ULiDARSensor::EncodeKittiBin: x, y, z, intensity as
//                                             float32, metres, Unreal Y negated; no points, no bytes
//
// WHERE THE EXPECTED BYTES COME FROM
// Every expected array below is HAND-DERIVED from the format — README_DVS.md "DVS2 binary
// layout", DVSEvt2Encoder.h's word layout, the Middlebury header and IEEE-754 float32 — one
// field per line, with the value beside it. None was captured from the encoder under test.
// (DVS.Evt2.MatchesReferenceEncoder, in DVSEvt2EncoderTests.cpp, pins the same word packing
// against RealisticSensorsForge's Python encoder.)
//
// No renderer and no world: the encoders are static functions (-nullrhi).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.DVS.Dvs2+RealisticSensors.DVS.Evt2+RealisticSensors.OpticalFlow.Flo+RealisticSensors.LiDAR.KittiBin; Quit"

#include "Misc/AutomationTest.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "CameraSensors/DVS/DVSTypes.h"
#include "CameraSensors/OpticalFlowSensor.h"
#include "LiDARSensors/LiDARSensor.h"
#include "LiDARSensors/LiDARTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** Length, then every byte: the first difference is named by offset. */
    template <int32 N>
    void TestBytes(FAutomationTestBase& Test, const TCHAR* What, const TArray<uint8>& Actual, const uint8 (&Expected)[N])
    {
        if (!Test.TestEqual(FString::Printf(TEXT("%s: byte count"), What), Actual.Num(), N))
        {
            return;
        }
        for (int32 i = 0; i < N; ++i)
        {
            if (Actual[i] != Expected[i])
            {
                Test.AddError(FString::Printf(TEXT("%s: byte %d is 0x%02X, expected 0x%02X"), What, i, Actual[i], Expected[i]));
                return;
            }
        }
    }
}

// ----------------------------------------------------------------------------
// DVS2 (.dvs)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDvs2BytesTest, "RealisticSensors.DVS.Dvs2.BytesMatchTheLayout", TestFlags)

bool FRSDvs2BytesTest::RunTest(const FString& Parameters)
{
    // Values whose bytes all differ, so a swapped field or byte order shows.
    TArray<FDVSEvent> Events;
    Events.Add(FDVSEvent(1, 2, 0x0102030406LL, 1));
    Events.Add(FDVSEvent(345, 259, 0x0102030A0BLL, 0));
    Events.Add(FDVSEvent(0, 0, 0x0102030B0CLL, 1));     // an event AT the window's end

    const uint8 Expected[] = {
        // offset 0: magic
        'D', 'V', 'S', '2',
        // offset 4: int64 frame number = 258 (0x0102)
        0x02, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        // offset 12: int64 capture_start_ns = 0x0102030405
        0x05, 0x04, 0x03, 0x02, 0x01, 0x00, 0x00, 0x00,
        // offset 20: int64 capture_end_ns = 0x0102030B0C
        0x0C, 0x0B, 0x03, 0x02, 0x01, 0x00, 0x00, 0x00,
        // offset 28: int32 image width = 346 (0x015A)
        0x5A, 0x01, 0x00, 0x00,
        // offset 32: int32 image height = 260 (0x0104)
        0x04, 0x01, 0x00, 0x00,
        // offset 36: int32 event count = 3
        0x03, 0x00, 0x00, 0x00,
        // offset 40: event 0 — uint16 x = 1, uint16 y = 2, int64 t_ns = 0x0102030406, uint8 polarity = 1
        0x01, 0x00,  0x02, 0x00,  0x06, 0x04, 0x03, 0x02, 0x01, 0x00, 0x00, 0x00,  0x01,
        // offset 53: event 1 — x = 345 (0x0159), y = 259 (0x0103), t_ns = 0x0102030A0B, polarity = 0
        0x59, 0x01,  0x03, 0x01,  0x0B, 0x0A, 0x03, 0x02, 0x01, 0x00, 0x00, 0x00,  0x00,
        // offset 66: event 2 — x = 0, y = 0, t_ns = 0x0102030B0C, polarity = 1
        0x00, 0x00,  0x00, 0x00,  0x0C, 0x0B, 0x03, 0x02, 0x01, 0x00, 0x00, 0x00,  0x01,
    };

    const TArray<uint8> Data = UDVSSensor::EncodeEventsToDvs2(Events, /*FrameNumber*/ 258,
        /*CaptureStartNs*/ 0x0102030405LL, /*CaptureEndNs*/ 0x0102030B0CLL, /*Width*/ 346, /*Height*/ 260);
    TestEqual(TEXT("40-byte header + 13 bytes per event"), Data.Num(), 40 + 13 * 3);
    TestBytes(*this, TEXT("DVS2"), Data, Expected);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDvs2EmptyTest, "RealisticSensors.DVS.Dvs2.EmptyBatchIsHeaderOnly", TestFlags)

bool FRSDvs2EmptyTest::RunTest(const FString& Parameters)
{
    const uint8 Expected[] = {
        'D', 'V', 'S', '2',
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,     // frame 0
        0xE8, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,     // capture_start_ns = 1000 (0x03E8)
        0xE8, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,     // capture_end_ns = 1000: the instant [T, T]
        0x02, 0x00, 0x00, 0x00,                             // width 2
        0x01, 0x00, 0x00, 0x00,                             // height 1
        0x00, 0x00, 0x00, 0x00,                             // no events
    };
    TestBytes(*this, TEXT("empty DVS2"), UDVSSensor::EncodeEventsToDvs2(TArray<FDVSEvent>(), 0, 1000, 1000, 2, 1), Expected);
    return true;
}

// ----------------------------------------------------------------------------
// Prophesee EVT2 (.evt2)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSEvt2BytesTest, "RealisticSensors.DVS.Evt2.BytesAreLittleEndianWords", TestFlags)

bool FRSEvt2BytesTest::RunTest(const FString& Parameters)
{
    // World-time-sized timestamps (five seconds in), handed over in the generator's pixel order —
    // the last in time first. In microseconds: 5000064 (TIME_HIGH 78126, low 0), 5000000 (78125,
    // 0) and 5000063 (78125, 63; 5000063999 ns floors to it).
    TArray<FDVSEvent> Events;
    Events.Add(FDVSEvent(2047, 0, 5000064000LL, 1));
    Events.Add(FDVSEvent(10, 20, 5000000000LL, 1));
    Events.Add(FDVSEvent(1, 2, 5000063999LL, 0));

    // word = tag << 28 | time_low << 22 | x << 11 | y; TIME_HIGH = 0x8 << 28 | (t_us >> 6).
    const uint8 Expected[] = {
        0x2D, 0x31, 0x01, 0x80,     // 0x8001312D  TIME_HIGH 78125 (0x1312D)
        0x14, 0x50, 0x00, 0x10,     // 0x10005014  CD_ON  low 0   x 10    y 20
        0x02, 0x08, 0xC0, 0x0F,     // 0x0FC00802  CD_OFF low 63  x 1     y 2
        0x2E, 0x31, 0x01, 0x80,     // 0x8001312E  TIME_HIGH 78126
        0x00, 0xF8, 0x3F, 0x10,     // 0x103FF800  CD_ON  low 0   x 2047  y 0
    };
    TestBytes(*this, TEXT("EVT2"), UDVSSensor::EncodeEventsToEvt2(Events), Expected);
    return true;
}

// ----------------------------------------------------------------------------
// Middlebury .flo
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFloBytesTest, "RealisticSensors.OpticalFlow.Flo.BytesMatchTheFormat", TestFlags)

bool FRSFloBytesTest::RunTest(const FString& Parameters)
{
    // 3 x 2 pixels, row-major: (dx, dy) per pixel.
    const TArray<float> FlowX = { 0.0f, 1.0f, -1.0f,   0.5f, 2.0f, -2.5f };
    const TArray<float> FlowY = { 0.0f, -1.0f, 1.0f,   0.25f, -4.0f, 8.0f };

    const uint8 Expected[] = {
        'P', 'I', 'E', 'H',                                 // the float 202021.25 (0x48454950)
        0x03, 0x00, 0x00, 0x00,                             // int32 width 3
        0x02, 0x00, 0x00, 0x00,                             // int32 height 2
        0x00, 0x00, 0x00, 0x00,  0x00, 0x00, 0x00, 0x00,    // (0, 0)        ( 0.0,   0.0)
        0x00, 0x00, 0x80, 0x3F,  0x00, 0x00, 0x80, 0xBF,    // (1, 0)        ( 1.0,  -1.0)
        0x00, 0x00, 0x80, 0xBF,  0x00, 0x00, 0x80, 0x3F,    // (2, 0)        (-1.0,   1.0)
        0x00, 0x00, 0x00, 0x3F,  0x00, 0x00, 0x80, 0x3E,    // (0, 1)        ( 0.5,   0.25)
        0x00, 0x00, 0x00, 0x40,  0x00, 0x00, 0x80, 0xC0,    // (1, 1)        ( 2.0,  -4.0)
        0x00, 0x00, 0x20, 0xC0,  0x00, 0x00, 0x00, 0x41,    // (2, 1)        (-2.5,   8.0)
    };
    TestBytes(*this, TEXT(".flo"), UOpticalFlowSensor::EncodeFlo(FlowX, FlowY, 3, 2), Expected);
    return true;
}

// ----------------------------------------------------------------------------
// KITTI .bin
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSKittiBinBytesTest, "RealisticSensors.LiDAR.KittiBin.BytesMatchTheFormat", TestFlags)

bool FRSKittiBinBytesTest::RunTest(const FString& Parameters)
{
    // Sensor-local Unreal centimetres in; KITTI metres out, Y negated.
    TArray<FLiDARPoint> Points;
    Points.AddDefaulted(2);
    Points[0].Position = FVector(100.0, 200.0, -50.0);
    Points[0].Intensity = 0.5f;
    Points[1].Position = FVector(-250.0, -400.0, 800.0);
    Points[1].Intensity = 0.25f;

    const uint8 Expected[] = {
        0x00, 0x00, 0x80, 0x3F,     // x  1.0
        0x00, 0x00, 0x00, 0xC0,     // y -2.0   (Unreal +200 cm)
        0x00, 0x00, 0x00, 0xBF,     // z -0.5
        0x00, 0x00, 0x00, 0x3F,     // intensity 0.5
        0x00, 0x00, 0x20, 0xC0,     // x -2.5
        0x00, 0x00, 0x80, 0x40,     // y  4.0   (Unreal -400 cm)
        0x00, 0x00, 0x00, 0x41,     // z  8.0
        0x00, 0x00, 0x80, 0x3E,     // intensity 0.25
    };
    TestBytes(*this, TEXT("KITTI .bin"), ULiDARSensor::EncodeKittiBin(Points), Expected);
    TestEqual(TEXT("no points: no bytes (an empty file, not a missing one)"), ULiDARSensor::EncodeKittiBin(TArray<FLiDARPoint>()).Num(), 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
