// Tests for the capture-time convention (ADR-0034): every per-frame record carries
// capture_start_ns / capture_end_ns, world-time integer nanoseconds, and nothing else of time.
//
// PURPOSE
// Each sensor family's start/end relationship, asserted where it is decided:
//
//   AtCaptureIsDoubleExact     FSensorTimingInfo::AtCapture: an instant (start == end) from the
//                              DOUBLE world clock (no float32 step), the measured interval
//   ExactIntegersPast2e53      the metadata builder writes the three integers as exact JSON
//                              integers (2^53+1, and past 1e17 where %.17g turns to exponent form)
//   InstantSensorAndTrackedActors  a world session: an instant sensor's metadata and TrackedActors
//                              share one capture_start_ns == capture_end_ns == the world time;
//                              no timestamp_ns / world_time / delta_time anywhere; exact past 2^53
//   MeasuredIntervalAfterSkip  after skipped FixedTimesteps the interval (and TrackedActors
//                              velocity) is the MEASURED gap, not one nominal step
//   IMUWindow                  rows and metadata span [previous sample, this sample]; the first
//                              is the instant [this, this]; the window is the IMU's OWN previous
//                              sample, not the capture source's; a hold row is [T, T] and flagged;
//                              a session start resets window and warmup together
//   IMUReadingsAcrossSkip      constant acceleration across a 6-step skip reads exactly a
//   DVSWindow                  the event window handed to the generator and written for the frame
//                              is [previous render, this render]; the first is empty [this, this]
//   DVSEventsInWindow          the CPU generator places every event inside the window, in every
//                              timestamp mode (Uniform's last event exactly at the end)
//   DVSZeroWindowKeepsReference an empty window answers an empty batch and keeps the reference
//   DVSWindowResets            the window advances only on a consumed render, and resets with
//                              the reference at a session start and at generator recreation
//   SessionStartResets         a new world session / controller capture session has no interval
//                              on its first capture
//   LiDARSliceCap              a long interval labels one revolution, with one Warning
//   LiDARZeroIntervalWritesEmptyFrame  a LiDAR capture with no interval (a session's first, or a
//                              second one at the same world time) is WRITTEN: point files with
//                              zero points, metadata with point_count 0 and a zero slice
//   LiDARZeroPointFramesAreSaid  a zero-point frame after the session's first is named in ONE
//                              Warning per session (no world time passed, or an interval too short
//                              for one point — that one is written too, not dropped); the first
//                              frame, the declared warm-up, is silent
//   NonCameraWarmupDeclared    LiDAR (1) and IMU (2) declare their warm-up in sensor_config, as the
//                              cameras do; a USensorBase sensor with none writes 0 / {}
//   IMUSynchronousCaptureFlushesRow  a synchronous capture leaves its CSV row on disk; a buffered
//                              one does not (FlushInterval)
//   IMUWarmupCompleteMatchesDeclaration  per-frame `warmup_complete` is false on exactly the frames
//                              the config declares (`warmup_frames`), true from the first full reading
//   WarmupAlwaysWritten        sensor_config's warm-up declaration: both keys always, 0 / {} when
//                              none; a channel widens warmup_frames to cover it (ADR-0034 Coverage)
//
// Beside them, on the same world-session fixture (it records TrackedActors):
//
//   WorldSubsystem.CaptureManual.PendingRescansBeforeCapture  a `capture` (Manual mode) made after
//                              an actor spawned and before the next world tick start dispatches the
//                              spawn's pending rescan first: the sensor has rescanned it when it
//                              captures, and an RS_Track-ed spawn is in that frame's TrackedActors
//
// The transient test world's clock does not advance on a broadcast OnWorldTickStart, so the
// world-session tests set UWorld::TimeSeconds by hand before each tick. Times are dyadic so
// every seconds -> ns conversion is exact.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.CaptureTime; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestDvsGeneratorFakes.h"
#include "../TestSinkFakes.h"
#include "CameraSensors/DVS/DVSEventGenerator_CPU.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorFileSink.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorMetadata.h"
#include "Core/SensorOutput.h"
#include "Core/SensorSink.h"
#include "Dom/JsonObject.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/FileManager.h"
#include "InertialSensors/IMUSensor.h"
#include "LiDARSensors/LiDARSensor.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FString CaptureTimeTestDir(const TCHAR* Leaf)
    {
        return FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                               TEXT("RealisticSensorsTests"), TEXT("CaptureTime"), Leaf);
    }

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    /** The integer TEXT after "Key": (read as text — a JSON reader would round it through a
     *  double). INDEX_NONE-ish sentinel MIN_int64 when the key is absent. */
    int64 JsonInt(const FString& Json, const TCHAR* Key, FString* OutToken = nullptr)
    {
        const FString Needle = FString::Printf(TEXT("\"%s\":"), Key);
        int32 At = Json.Find(Needle);
        if (At == INDEX_NONE)
        {
            return MIN_int64;
        }
        At += Needle.Len();
        while (At < Json.Len() && FChar::IsWhitespace(Json[At])) { ++At; }
        int32 End = At;
        while (End < Json.Len() && (FChar::IsAlnum(Json[End]) || Json[End] == TEXT('-')
               || Json[End] == TEXT('+') || Json[End] == TEXT('.'))) { ++End; }
        const FString Token = Json.Mid(At, End - At);
        if (OutToken) { *OutToken = Token; }
        for (const TCHAR C : Token)
        {
            if (!FChar::IsDigit(C) && C != TEXT('-')) { return MIN_int64; }   // not an integer literal
        }
        return FCString::Atoi64(*Token);
    }

    const FString& PayloadText(const FSensorOutputRecord& R) { return R.Payload->GetText(); }

    int32 CountOf(const FString& Haystack, const TCHAR* Needle)
    {
        // NOTE: the search stops at the string's end itself. FString::Find clamps its start to the
        // LAST character (Ref: UE 5.8 String.cpp.inl, Find: Clamp(StartPosition, 0, Len - 1)), so
        // continuing past a match that ends the string finds that match again, for ever.
        int32 N = 0;
        for (int32 At = Haystack.Find(Needle); At != INDEX_NONE;
             At = At + 1 < Haystack.Len() ? Haystack.Find(Needle, ESearchCase::CaseSensitive, ESearchDir::FromStart, At + 1) : INDEX_NONE)
        {
            ++N;
        }
        return N;
    }

    /** The removed per-frame keys (ADR-0034 decision 2) — none may appear in any frame file. */
    void TestNoOldTimeKeys(FAutomationTestBase& T, const FString& What, const FString& Json)
    {
        for (const TCHAR* Old : { TEXT("\"timestamp_ns\""), TEXT("\"world_time\""), TEXT("\"delta_time\""),
                                  TEXT("\"capture_world_time\"") })
        {
            T.TestFalse(FString::Printf(TEXT("%s carries no %s"), *What, Old), Json.Contains(Old));
        }
    }

    /** A movable actor the world subsystem tracks (RS_Track): a root that SetActorLocation moves. */
    AActor* SpawnTrackedActor(UWorld* World)
    {
        AActor* A = World->SpawnActor<AActor>();
        USceneComponent* Root = NewObject<USceneComponent>(A, TEXT("Root"));
        Root->SetMobility(EComponentMobility::Movable);
        A->SetRootComponent(Root);
        A->AddInstanceComponent(Root);
        Root->RegisterComponent();
        A->Tags.Add(FName(TEXT("RS_Track")));
        return A;
    }

    /** A world-session fixture: FixedTimestep 0.125 s, one instant test sensor exporting its
     *  metadata, the session's and the sensor's records into one recording sink. */
    struct FSessionFixture
    {
        static constexpr float Step = 0.125f;

        RealisticSensorsTests::FControllerFixture Fx;
        TScopedSink<FRecordingSink> Rec;
        USensorWorldSubsystem* WS = nullptr;
        UTestSensor* Sensor = nullptr;
        AActor* Tracked = nullptr;

        explicit FSessionFixture(const TCHAR* SinkName) : Rec(SinkName)
        {
            WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
            if (!WS) { return; }
            WS->Sinks = { Rec.Name };
            Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::World);
            Sensor->bExportMetadataOnCapture = true;
            WS->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));
            Tracked = SpawnTrackedActor(Fx.World);
        }

        bool Start(const TCHAR* Session)
        {
            return WS && WS->StartRecording(ERSRecordingMode::FixedTimestep, Step, Session, TEXT("RealisticSensorsTests"));
        }

        /** Set the world clock, then broadcast one tick of Dt. */
        void TickAt(double WorldSeconds, float Dt)
        {
            Fx.World->TimeSeconds = WorldSeconds;
            FWorldDelegates::OnWorldTickStart.Broadcast(Fx.World, LEVELTICK_All, Dt);
        }

        const FSensorOutputRecord* TrackedAt(int64 Frame) const
        {
            for (const FSensorOutputRecord* R : Rec->Frames(TEXT("TrackedActors")))
            {
                if (R->FrameNumber == Frame) { return R; }
            }
            return nullptr;
        }
        const FSensorOutputRecord* Meta(int64 Frame) const
        {
            for (const FSensorOutputRecord* R : Rec->Frames(Sensor->GetCommonSettings().MetadataSubfolder))
            {
                if (R->FrameNumber == Frame && R->SensorName == Sensor->GetSensorName()) { return R; }
            }
            return nullptr;
        }
    };

    /** The tracked actor's velocity.linear[0] in a TrackedActors JSON; NaN when absent. */
    double LinearVelocityX(const FString& Json)
    {
        TSharedPtr<FJsonObject> Root;
        if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid())
        {
            return std::numeric_limits<double>::quiet_NaN();
        }
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (!Root->TryGetArrayField(TEXT("actors"), Actors) || Actors->Num() != 1)
        {
            return std::numeric_limits<double>::quiet_NaN();
        }
        const TSharedPtr<FJsonObject>* Velocity = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* Linear = nullptr;
        if (!(*Actors)[0]->AsObject()->TryGetObjectField(TEXT("velocity"), Velocity)
            || !(*Velocity)->TryGetArrayField(TEXT("linear"), Linear) || Linear->Num() != 3)
        {
            return std::numeric_limits<double>::quiet_NaN();
        }
        return (*Linear)[0]->AsNumber();
    }
}

// ----------------------------------------------------------------------------
// AtCapture: an instant from the double world clock, and the measured interval
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeAtCaptureTest, "RealisticSensors.CaptureTime.AtCaptureIsDoubleExact", TestFlags)

bool FRSCaptureTimeAtCaptureTest::RunTest(const FString& Parameters)
{
    // 40.000001 s: a float32 has a 3.8 us step there (it would read 40.000000 s).
    const FSensorTimingInfo First = FSensorTimingInfo::AtCapture(3, 40.000001, INDEX_NONE);
    TestEqual(TEXT("frame number"), First.FrameNumber, 3LL);
    TestEqual(TEXT("the capture instant is the DOUBLE world time in ns (no float32 step)"), First.CaptureEndNs, 40000001000LL);
    TestEqual(TEXT("an instant: start == end"), First.CaptureStartNs, First.CaptureEndNs);
    TestEqual(TEXT("no previous capture: no interval"), First.IntervalNs, 0LL);
    TestFalse(TEXT("...and HasInterval says so"), First.HasInterval());

    const FSensorTimingInfo Next = FSensorTimingInfo::AtCapture(4, 41.25, First.CaptureEndNs);
    TestEqual(TEXT("the interval is MEASURED from the previous capture"), Next.IntervalNs, 1249999000LL);
    TestEqual(TEXT("...in seconds, as a double"), Next.GetIntervalSeconds(), 1.249999);

    const FSensorTimingInfo Earlier = FSensorTimingInfo::AtCapture(5, 1.0, First.CaptureEndNs);
    TestEqual(TEXT("a previous capture LATER than this one (a restarted world clock) is no interval"), Earlier.IntervalNs, 0LL);
    return true;
}

// ----------------------------------------------------------------------------
// The builder writes exact integers
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeExactIntegersTest, "RealisticSensors.CaptureTime.ExactIntegersPast2e53", TestFlags)

bool FRSCaptureTimeExactIntegersTest::RunTest(const FString& Parameters)
{
    struct FCase { int64 Start; int64 End; const TCHAR* Why; };
    const FCase Cases[] = {
        { 9007199254740993LL, 9007199254740995LL, TEXT("2^53+1 / 2^53+3: a double rounds both") },
        { 100000000000000001LL, 100000000000000001LL, TEXT("1e17+1: %.17g of a double prints exponent form") },
    };
    for (const FCase& C : Cases)
    {
        for (const bool bPretty : { true, false })
        {
            FSensorMetadataBuilder Builder;
            Builder.SetCaptureTime(7, C.Start, C.End);
            const FString Json = Builder.ToJSON(bPretty);
            const FString What = FString::Printf(TEXT("[%s, %s]"), C.Why, bPretty ? TEXT("pretty") : TEXT("condensed"));
            FString Token;
            TestEqual(What + TEXT(" capture_start_ns is the exact integer"), JsonInt(Json, TEXT("capture_start_ns"), &Token), C.Start);
            TestEqual(What + TEXT(" capture_start_ns text"), Token, FString::Printf(TEXT("%lld"), C.Start));
            TestEqual(What + TEXT(" capture_end_ns is the exact integer"), JsonInt(Json, TEXT("capture_end_ns")), C.End);
            TestEqual(What + TEXT(" frame is an integer"), JsonInt(Json, TEXT("frame")), 7LL);
            TestNoOldTimeKeys(*this, What, Json);
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// A world session: an instant sensor and TrackedActors share one instant
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeInstantTest, "RealisticSensors.CaptureTime.InstantSensorAndTrackedActors", TestFlags)

bool FRSCaptureTimeInstantTest::RunTest(const FString& Parameters)
{
    FSessionFixture S(TEXT("rs_test_ctime_instant"));
    if (!S.WS || !S.Start(TEXT("CaptureTimeInstant")))
    {
        AddError(TEXT("no world subsystem, or StartRecording refused"));
        return false;
    }
    // Frame 0 at 10 s; frame 1 past 2^53 ns (~104.25 days of world time).
    const double Times[] = { 10.0, 9007300.5 };
    S.TickAt(Times[0], FSessionFixture::Step);
    S.TickAt(Times[1], FSessionFixture::Step);
    S.WS->StopRecording();

    for (int64 Frame = 0; Frame < 2; ++Frame)
    {
        const int64 Want = FSensorTimingInfo::WorldSecondsToNs(Times[Frame]);
        const FSensorOutputRecord* Meta = S.Meta(Frame);
        const FSensorOutputRecord* Tracked = S.TrackedAt(Frame);
        if (!TestNotNull(*FString::Printf(TEXT("frame %lld: the sensor's metadata"), Frame), Meta)
            || !TestNotNull(*FString::Printf(TEXT("frame %lld: TrackedActors"), Frame), Tracked))
        {
            return false;
        }
        for (const FSensorOutputRecord* R : { Meta, Tracked })
        {
            const FString What = FString::Printf(TEXT("frame %lld %s"), Frame, *R->Channel);
            const FString& Json = PayloadText(*R);
            TestEqual(What + TEXT(": capture_start_ns is the world time"), JsonInt(Json, TEXT("capture_start_ns")), Want);
            TestEqual(What + TEXT(": an instant: capture_end_ns == capture_start_ns"), JsonInt(Json, TEXT("capture_end_ns")), Want);
            TestEqual(What + TEXT(": the record carries the file's start"), R->CaptureStartNs, Want);
            TestEqual(What + TEXT(": the record carries the file's end"), R->CaptureEndNs, Want);
            TestEqual(What + TEXT(": frame"), JsonInt(Json, TEXT("frame")), Frame);
            TestNoOldTimeKeys(*this, What, Json);
        }
    }
    TestTrue(TEXT("frame 1 is past 2^53 ns (the exact-integer case is exercised)"),
        FSensorTimingInfo::WorldSecondsToNs(Times[1]) > 9007199254740992LL);
    return true;
}

// ----------------------------------------------------------------------------
// Pending late-spawn rescans are dispatched before a world Manual capture
// ----------------------------------------------------------------------------
//
// The world copy of Controller.Driver.PendingRescansBeforeCapture: FSensorCaptureDriver::Capture
// dispatches them for every owner (before testbed 2.1c B1 the world's `capture` path did not, and a
// spawn waited for the next tick start).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSWorldCaptureManualRescansBeforeCaptureTest,
    "RealisticSensors.WorldSubsystem.CaptureManual.PendingRescansBeforeCapture", TestFlags)

bool FRSWorldCaptureManualRescansBeforeCaptureTest::RunTest(const FString& Parameters)
{
    FSessionFixture S(TEXT("rs_test_world_manual_rescans"));
    if (!S.WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    // What its BeginPlay does: the world's sensor list too, which the rescans go through.
    FSensorInterfaceUtils::RegisterSensorWithControllers(S.Sensor);
    S.Fx.World->TimeSeconds = 2.0;
    if (!TestTrue(TEXT("the Manual world session started"), S.WS->StartRecording(ERSRecordingMode::Manual,
            FSessionFixture::Step, TEXT("WorldManualRescans"), TEXT("RealisticSensorsTests"))))
    {
        return false;
    }

    // Two actors spawn between ticks, one of them tracked; no world tick start runs before the capture.
    const AActor* Late = S.Fx.World->SpawnActor<AActor>();
    AActor* LateTracked = SpawnTrackedActor(S.Fx.World);
    LateTracked->Tags.Add(FName(TEXT("RS_Name:LateTracked")));
    TestFalse(TEXT("precondition: the spawn's rescan is still pending"), S.Sensor->RescannedActors.Contains(Late));

    int64 Frame = -1;
    TArray<FSensorCaptureReport> Report;
    bool bFlushed = false;
    double FlushMs = 0.0;
    FString Error;
    if (!TestTrue(TEXT("capture succeeds"), S.WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error)))
    {
        AddError(Error);
        return false;
    }
    TestEqual(TEXT("precondition: the sensor captured once"), S.Sensor->CaptureCount, 1);
    TestTrue(TEXT("the capture dispatched the pending rescans"),
        S.Sensor->RescannedActors.Contains(Late) && S.Sensor->RescannedActors.Contains(LateTracked));
    TestEqual(TEXT("...before the sensor captured"), S.Sensor->RescansSeenAtLastCapture, S.Sensor->RescannedActors.Num());
    const FSensorOutputRecord* Tracked = S.TrackedAt(Frame);
    if (TestNotNull(TEXT("the frame's TrackedActors"), Tracked))
    {
        TestTrue(TEXT("the RS_Track-ed spawn is in that frame's TrackedActors"), PayloadText(*Tracked).Contains(TEXT("\"LateTracked\"")));
    }
    S.WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// The measured interval after skipped FixedTimesteps
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeMeasuredIntervalTest, "RealisticSensors.CaptureTime.MeasuredIntervalAfterSkip", TestFlags)

bool FRSCaptureTimeMeasuredIntervalTest::RunTest(const FString& Parameters)
{
    FSessionFixture S(TEXT("rs_test_ctime_skip"));
    if (!S.WS)
    {
        AddError(TEXT("no world subsystem"));
        return false;
    }
    S.Fx.World->TimeSeconds = 0.875;                  // the session starts one step before frame 0
    if (!S.Start(TEXT("CaptureTimeSkip")))
    {
        AddError(TEXT("no world subsystem, or StartRecording refused"));
        return false;
    }
    constexpr float Step = FSessionFixture::Step;
    // A session's first capture has no interval (StartRecording resets it; SessionStartResets).
    S.TickAt(1.0, Step);                              // frame 0
    S.TickAt(1.125, Step);                            // frame 1: one step later
    S.Tracked->SetActorLocation(FVector(100.0, 0.0, 0.0));
    S.TickAt(2.0, 7.0f * Step);                       // frame 2: 7 steps later — 5 skipped, 1 owed
    const int64 Skipped = S.WS->GetCurrentSession().TotalTimestepsSkipped;
    S.TickAt(2.0, 0.0f);                              // paused: the owed step waits, 2.0 is not captured twice
    S.TickAt(2.125, Step);                            // frame 3: the owed step, at the next instant
    S.WS->StopRecording();

    TestEqual(TEXT("precondition: five timesteps were skipped"), Skipped, 5LL);
    const TArray<FSensorTimingInfo>& T = S.Sensor->ObservedTimings;
    if (!TestEqual(TEXT("four captures"), T.Num(), 4))
    {
        return false;
    }
    TestEqual(TEXT("frame 0: the world's first capture has no interval"), T[0].IntervalNs, 0LL);
    TestEqual(TEXT("frame 1: one step"), T[1].IntervalNs, 125000000LL);
    TestEqual(TEXT("frame 2: the MEASURED gap across the skip (7 steps), not one nominal step"), T[2].IntervalNs, 875000000LL);
    TestEqual(TEXT("frame 3: one step after frame 2 (never a zero interval)"), T[3].IntervalNs, 125000000LL);
    for (int32 i = 0; i < T.Num(); ++i)
    {
        TestEqual(FString::Printf(TEXT("frame %d: an instant"), i), T[i].CaptureStartNs, T[i].CaptureEndNs);
    }

    // TrackedActors velocity divides by the same measured interval: 100 cm over 0.875 s.
    const FSensorOutputRecord* Moved = S.TrackedAt(2);
    if (TestNotNull(TEXT("frame 2 TrackedActors (the actor moved, so it is emitted)"), Moved))
    {
        TestEqual(TEXT("velocity = displacement / MEASURED interval (100 cm / 0.875 s)"),
            LinearVelocityX(PayloadText(*Moved)), 100.0 / 0.875, 1e-6);
    }
    return true;
}

// ----------------------------------------------------------------------------
// IMU: [previous sample, this sample]
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeIMUWindowTest, "RealisticSensors.CaptureTime.IMUWindow", TestFlags)

bool FRSCaptureTimeIMUWindowTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Rec(TEXT("rs_test_ctime_imu"));

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Imu->GetCommonSettings().Sinks = { Rec.Name, FName(RS::FileSinkName) };
    const FString OutDir = CaptureTimeTestDir(TEXT("IMU"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Imu->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Imu->FlushInterval = 0;                         // the file sink buffers the rows until shutdown
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    Imu->InitializeSensor();

    // (world seconds of the capture, the capture SOURCE's previous capture, expected window start)
    struct FStep { double At; int64 SourcePrevNs; int64 WantStartNs; };
    const FStep Steps[] = {
        { 5.0,   INDEX_NONE,        5000000000LL },   // first sample: the instant [this, this]
        { 5.125, 5000000000LL,      5000000000LL },   // [previous sample, this]
        { 5.625, 5125000000LL,      5125000000LL },   // across a gap: the measured window
        { 6.0,   5875000000LL,      5625000000LL },   // the SOURCE captured at 5.875 without this
                                                      // IMU: the window is the IMU's own previous sample
    };
    constexpr int32 N = UE_ARRAY_COUNT(Steps);
    for (int32 i = 0; i < N; ++i)
    {
        TestTrue(FString::Printf(TEXT("capture %d accepted"), i),
            Imu->PerformCapture(FSensorTimingInfo::AtCapture(i, Steps[i].At, Steps[i].SourcePrevNs)));
    }

    // The rows the sensor emitted (the table "IMU samples"), as the text imu_data.csv holds for them.
    FString Header;
    TArray<FString> CsvRows = Rec->RowLines(ESensorRowTable::ImuSamples, &Header);
    const TArray<const FSensorOutputRecord*> Metas = Rec->Frames(Imu->GetCommonSettings().MetadataSubfolder);
    if (!TestEqual(TEXT("one row per capture"), CsvRows.Num(), N)
        || !TestEqual(TEXT("one metadata record per capture"), Metas.Num(), N))
    {
        Imu->ShutdownSensor();
        return false;
    }
    TestEqual(TEXT("the table's columns name the window"), Header,
        FString(TEXT("capture_start_ns,capture_end_ns,accel_x,accel_y,accel_z,gyro_x,gyro_y,gyro_z,hold")));
    for (int32 i = 0; i < N; ++i)
    {
        const int64 EndNs = FSensorTimingInfo::WorldSecondsToNs(Steps[i].At);
        const FString Prefix = FString::Printf(TEXT("%lld,%lld,"), Steps[i].WantStartNs, EndNs);
        TestTrue(FString::Printf(TEXT("row %d starts '%s' (got '%s')"), i, *Prefix, *CsvRows[i]),
            CsvRows[i].StartsWith(Prefix));
        const FString& Json = PayloadText(*Metas[i]);
        TestEqual(FString::Printf(TEXT("metadata %d: capture_start_ns = the window start"), i),
            JsonInt(Json, TEXT("capture_start_ns")), Steps[i].WantStartNs);
        TestEqual(FString::Printf(TEXT("metadata %d: capture_end_ns = this sample"), i), JsonInt(Json, TEXT("capture_end_ns")), EndNs);
        TestEqual(FString::Printf(TEXT("record %d: start"), i), Metas[i]->CaptureStartNs, Steps[i].WantStartNs);
        TestEqual(FString::Printf(TEXT("record %d: end"), i), Metas[i]->CaptureEndNs, EndNs);
        TestNoOldTimeKeys(*this, FString::Printf(TEXT("IMU metadata %d"), i), Json);
        TestTrue(FString::Printf(TEXT("row %d is not a hold"), i), CsvRows[i].EndsWith(TEXT(",0")));
        TestTrue(FString::Printf(TEXT("metadata %d: hold false"), i), Json.Contains(TEXT("\"hold\": false")));
    }

    // A HOLD: a second sample at the same world time — window [T, T], the previous reading, flagged.
    const FIMUReading Before = Imu->CurrentReading;
    TestTrue(TEXT("hold capture accepted"), Imu->PerformCapture(FSensorTimingInfo::AtCapture(N, 6.0, 6000000000LL)));
    CsvRows = Rec->RowLines(ESensorRowTable::ImuSamples);
    TestTrue(FString::Printf(TEXT("the hold row is [T, T] and flagged (got '%s')"), *CsvRows.Last()),
        CsvRows.Num() == N + 1 && CsvRows.Last().StartsWith(TEXT("6000000000,6000000000,")) && CsvRows.Last().EndsWith(TEXT(",1")));
    TestTrue(TEXT("...and repeats the previous reading"), Imu->CurrentReading.Accelerometer == Before.Accelerometer
        && Imu->CurrentReading.Gyroscope == Before.Gyroscope);
    {
        const TArray<const FSensorOutputRecord*> All = Rec->Frames(Imu->GetCommonSettings().MetadataSubfolder);
        TestTrue(TEXT("the hold metadata says so"), PayloadText(*All.Last()).Contains(TEXT("\"hold\": true")));
    }

    // A new session resets the window AND the finite-difference state: the next row is the instant
    // [this, this] with the warmup reading, although the IMU sampled 1.5 s earlier.
    Imu->OnRecordingSessionStarted();
    TestTrue(TEXT("first capture of the new session accepted"),
        Imu->PerformCapture(FSensorTimingInfo::AtCapture(0, 7.5, INDEX_NONE)));
    CsvRows = Rec->RowLines(ESensorRowTable::ImuSamples);
    if (TestEqual(TEXT("the new session emits one more row"), CsvRows.Num(), N + 2))
    {
        TestTrue(FString::Printf(TEXT("a session's first row is [this, this] (got '%s')"), *CsvRows.Last()),
            CsvRows.Last().StartsWith(TEXT("7500000000,7500000000,")));
    }
    TestEqual(TEXT("...and restarts the warmup"), Imu->WarmupFrames, 1);
    Imu->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------
// IMU readings: constant acceleration across a skip reads exactly that acceleration
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeIMUReadingsTest, "RealisticSensors.CaptureTime.IMUReadingsAcrossSkip", TestFlags)

bool FRSCaptureTimeIMUReadingsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Rec(TEXT("rs_test_ctime_imu_acc"));

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Imu->GetCommonSettings().Sinks = { Rec.Name, FName(RS::FileSinkName) };
    const FString OutDir = CaptureTimeTestDir(TEXT("IMUAcc"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Imu->GetCommonSettings().OutputPath = OutDir;
    Imu->FlushInterval = 0;
    Imu->Config.bIncludeGravity = false;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    Imu->InitializeSensor();

    // x(t) = a t^2 / 2 along X, a = 200 cm/s^2 = 2 m/s^2; samples 1 step, then a 6-step skip,
    // then 1 step. Unequal windows: dividing by this window alone reads 0.583 a at the skip.
    constexpr double A = 200.0;
    const double T[] = { 0.0, 0.125, 0.875, 1.0 };
    for (int32 i = 0; i < 4; ++i)
    {
        Imu->SetWorldLocation(FVector(0.5 * A * T[i] * T[i], 0.0, 0.0));
        Imu->PerformCapture(FSensorTimingInfo::AtCapture(i, 10.0 + T[i],
            i == 0 ? INDEX_NONE : FSensorTimingInfo::WorldSecondsToNs(10.0 + T[i - 1])));
        if (i >= 2)
        {
            TestEqual(FString::Printf(TEXT("sample %d (after a %s window): accel x = a exactly"), i,
                i == 2 ? TEXT("6-step") : TEXT("1-step")), Imu->CurrentReading.Accelerometer.X, 2.0, 1e-3);
            TestEqual(FString::Printf(TEXT("sample %d: accel y"), i), Imu->CurrentReading.Accelerometer.Y, 0.0, 1e-6);
        }
    }
    Imu->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------
// DVS: [previous render, this render]
// ----------------------------------------------------------------------------

namespace
{
    /** Records the window each ProcessFrame is given and answers with a batch holding one event
     *  in the middle of it (none for an empty window). */
    class FWindowRecordingGenerator : public RealisticSensorsTests::FTestDvsGeneratorBase
    {
    public:
        struct FCall { int64 Frame; int64 StartNs; int64 EndNs; };
        TArray<FCall> Calls;
        TArray<FDVSEventBatch> Pending;
        bool bConsume = true;      // false: refuse the frame, as a failed pixel copy does
        int32 ResetCount = 0;

        virtual bool ProcessFrame(UTextureRenderTarget2D*, int64 FrameNumber, int64 CaptureStartNs,
            int64 CaptureEndNs, const FTransform& CaptureTransform, bool /*bBlockingReadback*/) override
        {
            Calls.Add({ FrameNumber, CaptureStartNs, CaptureEndNs });
            if (!bConsume)
            {
                return false;
            }
            FDVSEventBatch& B = AddBatch(Pending, FrameNumber, CaptureStartNs, CaptureEndNs, CaptureTransform, 4, 4);
            if (CaptureEndNs > CaptureStartNs)
            {
                B.Add(1, 1, (CaptureStartNs + CaptureEndNs) / 2, DVSPolarity::Positive);
            }
            return true;
        }
        virtual bool PollResults(FDVSEventBatch& OutBatch) override
        {
            if (Pending.IsEmpty()) { return false; }
            OutBatch = Pending[0];
            Pending.RemoveAt(0);
            return true;
        }
        virtual bool HasPendingResults() const override { return !Pending.IsEmpty(); }
        virtual int32 GetPendingCount() const override { return Pending.Num(); }
        virtual int64 GetOldestPendingFrame() const override { return OldestFrameOf(Pending); }
        virtual void FlushAllPending(TArray<FDVSEventBatch>& OutBatches) override { OutBatches.Append(Pending); Pending.Reset(); }
        virtual void Reset() override { ++ResetCount; }
        virtual EDVSProcessingMode GetProcessingMode() const override { return EDVSProcessingMode::CPU; }
        virtual int32 GetTypicalLatencyFrames() const override { return 0; }
        virtual int32 GetMaxRequestsInFlight() const override { return 0; }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeDVSWindowTest, "RealisticSensors.CaptureTime.DVSWindow", TestFlags)

bool FRSCaptureTimeDVSWindowTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Rec(TEXT("rs_test_ctime_dvs"));

    UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor);
    Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Dvs->GetCommonSettings().Sinks = { Rec.Name, FName(RS::FileSinkName) };
    const FString OutDir = CaptureTimeTestDir(TEXT("DVS"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Dvs->GetCommonSettings().OutputPath = OutDir;
    Dvs->Outputs.Reset();                    // no event files, no source RGB (nothing is rendered)
    Dvs->bEnableVisualizationRT = false;
    Dvs->Config.bEnableDiagnosticLog = false;
    Fx.HostActor->AddInstanceComponent(Dvs);
    Dvs->RegisterComponent();

    // Not initialized (that would render): the generator is a fake, and the render target only
    // has to exist — ProcessCapturedData hands it to the generator, which never reads it here.
    FWindowRecordingGenerator* Gen = new FWindowRecordingGenerator();
    Dvs->Generator = TUniquePtr<IDVSEventGenerator>(Gen);
    Dvs->RenderTarget = NewObject<UTextureRenderTarget2D>(Dvs);
    Dvs->PreviousRenderNs = INDEX_NONE;      // as a freshly created generator leaves it

    const double Renders[] = { 3.0, 3.25, 4.0 };
    constexpr int32 N = UE_ARRAY_COUNT(Renders);
    int64 SourcePrev = INDEX_NONE;
    for (int32 i = 0; i < N; ++i)
    {
        const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(i, Renders[i], SourcePrev);
        SourcePrev = Timing.CaptureEndNs;
        Dvs->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);   // what PerformCapture records before it
        Dvs->ProcessCapturedData(Timing);
        Dvs->GetFramePipelineForTest().FlushFrameWorker();   // its delivery (the DVS's frames are computed on the frame worker)
    }

    if (!TestEqual(TEXT("the generator saw every render"), Gen->Calls.Num(), N))
    {
        return false;
    }
    const TArray<const FSensorOutputRecord*> Metas = Rec->Frames(Dvs->GetCommonSettings().MetadataSubfolder);
    if (!TestEqual(TEXT("one metadata record per render"), Metas.Num(), N))
    {
        return false;
    }
    for (int32 i = 0; i < N; ++i)
    {
        const int64 ThisNs = FSensorTimingInfo::WorldSecondsToNs(Renders[i]);
        const int64 WantStart = i == 0 ? ThisNs : FSensorTimingInfo::WorldSecondsToNs(Renders[i - 1]);
        const FString What = FString::Printf(TEXT("render %d"), i);
        TestEqual(What + TEXT(": window start handed to the generator = the previous render (first: this one)"),
            Gen->Calls[i].StartNs, WantStart);
        TestEqual(What + TEXT(": window end = this render"), Gen->Calls[i].EndNs, ThisNs);

        const FString& Json = PayloadText(*Metas[i]);
        TestEqual(What + TEXT(": capture_start_ns = the window start"), JsonInt(Json, TEXT("capture_start_ns")), WantStart);
        TestEqual(What + TEXT(": capture_end_ns = this render"), JsonInt(Json, TEXT("capture_end_ns")), ThisNs);
        TestEqual(What + TEXT(": record start"), Metas[i]->CaptureStartNs, WantStart);
        TestEqual(What + TEXT(": record end"), Metas[i]->CaptureEndNs, ThisNs);
        TestEqual(What + TEXT(": the window is written ONCE (dvs_stats carries no copy)"), CountOf(Json, TEXT("\"capture_start_ns\"")), 1);
        TestNoOldTimeKeys(*this, What, Json);
    }
    return true;
}

// ----------------------------------------------------------------------------
// The CPU generator places every event inside the window it is given
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeDVSEventsInWindowTest, "RealisticSensors.CaptureTime.DVSEventsInWindow", TestFlags)

bool FRSCaptureTimeDVSEventsInWindowTest::RunTest(const FString& Parameters)
{
    constexpr int32 W = 4, H = 4;
    // A span whose float32 rounds UP (250000015 -> 250000016): the float t * span put Uniform's
    // last event one nanosecond past the window end.
    const int64 StartNs = 3000000000LL, EndNs = 3250000015LL;
    const TPair<EDVSTimestampMode, const TCHAR*> Modes[] = {
        { EDVSTimestampMode::Uniform, TEXT("Uniform") },
        { EDVSTimestampMode::RateBased, TEXT("RateBased") },
        { EDVSTimestampMode::Stochastic, TEXT("Stochastic") },
    };
    for (const TPair<EDVSTimestampMode, const TCHAR*>& Mode : Modes)
    {
        FDVSEventGenerator_CPU Gen;
        FDVSConfig Config;
        Config.TimestampMode = Mode.Key;
        if (!TestTrue(FString::Printf(TEXT("[%s] the CPU generator initializes"), Mode.Value), Gen.Initialize(W, H, Config)))
        {
            return false;
        }
        // A bright frame against the zero reference: every pixel crosses the threshold several times.
        TArray<FLinearColor> Pixels;
        Pixels.Init(FLinearColor(20.f, 20.f, 20.f, 1.f), W * H);
        const FDVSEventBatch Batch = Gen.ProcessPixels(Pixels, 1, StartNs, EndNs, FTransform::Identity);

        TestTrue(FString::Printf(TEXT("[%s] events were generated (%d)"), Mode.Value, Batch.Num()), Batch.Num() > 0);
        TestEqual(FString::Printf(TEXT("[%s] the batch carries the window start"), Mode.Value), Batch.CaptureStartNs, StartNs);
        TestEqual(FString::Printf(TEXT("[%s] the batch carries the window end"), Mode.Value), Batch.CaptureEndNs, EndNs);
        int32 Outside = 0;
        int64 Latest = MIN_int64;
        for (const FDVSEvent& E : Batch.Events)
        {
            Outside += (E.TimestampNs < StartNs || E.TimestampNs > EndNs) ? 1 : 0;
            Latest = FMath::Max(Latest, E.TimestampNs);
        }
        TestEqual(FString::Printf(TEXT("[%s] every event lies inside [previous render, this render] (latest %lld, end %lld)"),
            Mode.Value, Latest, EndNs), Outside, 0);
        if (Mode.Key == EDVSTimestampMode::Uniform)
        {
            TestEqual(TEXT("[Uniform] the last event is exactly the window end"), Latest, EndNs);
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// A zero-length DVS window keeps the reference (the change is reported next window)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeDVSZeroWindowTest, "RealisticSensors.CaptureTime.DVSZeroWindowKeepsReference", TestFlags)

bool FRSCaptureTimeDVSZeroWindowTest::RunTest(const FString& Parameters)
{
    constexpr int32 W = 4, H = 4;
    FDVSEventGenerator_CPU Gen;
    FDVSConfig Config;
    if (!TestTrue(TEXT("the CPU generator initializes"), Gen.Initialize(W, H, Config)))
    {
        return false;
    }
    Gen.bIsFirstFrame = false;   // past the reference frame (a real one needs a rendered target)
    const TArray<float> RefBefore = Gen.ReferenceLogLum;

    // Two captures at one world time: the window [T, T] is empty. The render target is never read
    // for it (a paused world produced no new image worth differencing), so a bare object serves.
    UTextureRenderTarget2D* Rt = NewObject<UTextureRenderTarget2D>(GetTransientPackage());
    const int64 T = 5000000000LL;
    TestTrue(TEXT("the empty window is consumed"), Gen.ProcessFrame(Rt, 7, T, T, FTransform::Identity, /*bBlockingReadback*/ false));
    FDVSEventBatch Empty;
    if (TestTrue(TEXT("...and answered with a batch"), Gen.PollResults(Empty)))
    {
        TestEqual(TEXT("no events in an empty window"), Empty.Num(), 0);
        TestEqual(TEXT("its window start"), Empty.CaptureStartNs, T);
        TestEqual(TEXT("its window end"), Empty.CaptureEndNs, T);
    }
    TestTrue(TEXT("the brightness reference is untouched"), Gen.ReferenceLogLum == RefBefore);

    // The next non-empty window reports the change against that same reference.
    TArray<FLinearColor> Pixels;
    Pixels.Init(FLinearColor(20.f, 20.f, 20.f, 1.f), W * H);
    const FDVSEventBatch Next = Gen.ProcessPixels(Pixels, 8, T, T + 250000000LL, FTransform::Identity);
    TestTrue(FString::Printf(TEXT("the change is reported in the next window (%d events)"), Next.Num()), Next.Num() > 0);
    return true;
}

// ----------------------------------------------------------------------------
// The DVS window resets where the reference does, and advances only on a consumed render
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeDVSWindowResetsTest, "RealisticSensors.CaptureTime.DVSWindowResets", TestFlags)

bool FRSCaptureTimeDVSWindowResetsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Rec(TEXT("rs_test_ctime_dvs_reset"));

    UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor);
    Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Dvs->GetCommonSettings().Sinks = { Rec.Name, FName(RS::FileSinkName) };
    const FString OutDir = CaptureTimeTestDir(TEXT("DVSResets"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Dvs->GetCommonSettings().OutputPath = OutDir;
    Dvs->Outputs.Reset();
    Dvs->bEnableVisualizationRT = false;
    Dvs->Config.bEnableDiagnosticLog = false;
    Dvs->Config.ProcessingMode = EDVSProcessingMode::CPU;   // the recreation sites build a real one
    Fx.HostActor->AddInstanceComponent(Dvs);
    Dvs->RegisterComponent();
    Dvs->RenderTarget = NewObject<UTextureRenderTarget2D>(Dvs);

    auto InstallFake = [Dvs]() -> FWindowRecordingGenerator*
    {
        FWindowRecordingGenerator* Gen = new FWindowRecordingGenerator();
        Dvs->Generator = TUniquePtr<IDVSEventGenerator>(Gen);
        return Gen;
    };
    auto Render = [Dvs](int64 Frame, double At)
    {
        Dvs->GetFramePipelineForTest().RecordFrame(Frame);   // what PerformCapture records before it
        Dvs->ProcessCapturedData(FSensorTimingInfo::AtCapture(Frame, At, INDEX_NONE));
        Dvs->GetFramePipelineForTest().FlushFrameWorker();   // its delivery (the DVS's frames are computed on the frame worker)
    };

    // (a) A render the generator did NOT consume is no reference: the window start stays put.
    FWindowRecordingGenerator* Gen = InstallFake();
    Dvs->PreviousRenderNs = INDEX_NONE;
    Render(0, 3.0);
    Gen->bConsume = false;
    Render(1, 3.25);
    TestEqual(TEXT("a refused render does not advance the window start"), Dvs->PreviousRenderNs, 3000000000LL);
    Gen->bConsume = true;
    Render(2, 3.5);
    if (TestEqual(TEXT("three renders reached the generator"), Gen->Calls.Num(), 3))
    {
        TestEqual(TEXT("the next window starts at the last CONSUMED render"), Gen->Calls[2].StartNs, 3000000000LL);
    }

    // (b) A session start resets the window AND the reference together.
    Dvs->OnRecordingSessionStarted();
    TestEqual(TEXT("session start: no window start"), Dvs->PreviousRenderNs, static_cast<int64>(INDEX_NONE));
    TestEqual(TEXT("session start: the generator's reference was reset"), Gen->ResetCount, 1);
    Render(3, 4.0);
    TestEqual(TEXT("a session's first window is [this, this]"), Gen->Calls.Last().StartNs, 4000000000LL);

    // (c) The generator recreation sites reset the window with the new generator's reference.
    TestEqual(TEXT("precondition: a window start exists"), Dvs->PreviousRenderNs, 4000000000LL);
    Dvs->OnRenderTargetCreated();                     // recreates the generator (a real CPU one)
    TestEqual(TEXT("OnRenderTargetCreated: no window start"), Dvs->PreviousRenderNs, static_cast<int64>(INDEX_NONE));
    Gen = InstallFake();
    Render(4, 4.5);
    TestEqual(TEXT("precondition: a window start exists again"), Dvs->PreviousRenderNs, 4500000000LL);
    Dvs->CreateGenerator();
    TestEqual(TEXT("CreateGenerator: no window start"), Dvs->PreviousRenderNs, static_cast<int64>(INDEX_NONE));
    Dvs->Generator.Reset();
    return true;
}

// ----------------------------------------------------------------------------
// Every session starts fresh: the world subsystem's and a controller's first capture has no interval
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeSessionStartResetsTest, "RealisticSensors.CaptureTime.SessionStartResets", TestFlags)

bool FRSCaptureTimeSessionStartResetsTest::RunTest(const FString& Parameters)
{
    {
        FSessionFixture S(TEXT("rs_test_ctime_session"));
        if (!S.WS || !S.Start(TEXT("CaptureTimeSessionA")))
        {
            AddError(TEXT("no world subsystem, or StartRecording refused"));
            return false;
        }
        S.TickAt(1.0, FSessionFixture::Step);
        S.TickAt(1.125, FSessionFixture::Step);
        S.WS->StopRecording();
        // A takeover-shaped restart: a NEW session in the same world, 0.875 s later.
        if (!S.Start(TEXT("CaptureTimeSessionB")))
        {
            AddError(TEXT("second StartRecording refused"));
            return false;
        }
        S.TickAt(2.0, FSessionFixture::Step);
        S.TickAt(2.125, FSessionFixture::Step);
        S.WS->StopRecording();
        const TArray<FSensorTimingInfo>& T = S.Sensor->ObservedTimings;
        if (TestEqual(TEXT("world: four captures over two sessions"), T.Num(), 4))
        {
            TestEqual(TEXT("world: session B's first capture has NO interval (not 0.875 s)"), T[2].IntervalNs, 0LL);
            TestEqual(TEXT("world: ...its second has one step"), T[3].IntervalNs, 125000000LL);
        }
    }
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Group);
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));
        Fx.Controller->StartCapturing();
        Fx.World->TimeSeconds = 1.0;  Fx.Controller->CaptureNow();
        Fx.World->TimeSeconds = 1.5;  Fx.Controller->CaptureNow();
        Fx.Controller->StopCapturing();
        Fx.Controller->StartCapturing();
        Fx.World->TimeSeconds = 3.0;  Fx.Controller->CaptureNow();
        Fx.Controller->StopCapturing();
        const TArray<FSensorTimingInfo>& T = Sensor->ObservedTimings;
        if (TestEqual(TEXT("controller: three captures"), T.Num(), 3))
        {
            TestEqual(TEXT("controller: its first capture has no interval"), T[0].IntervalNs, 0LL);
            TestEqual(TEXT("controller: the MEASURED interval"), T[1].IntervalNs, 500000000LL);
            TestEqual(TEXT("controller: a new capture session's first capture has no interval"), T[2].IntervalNs, 0LL);
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// LiDAR: a slice never exceeds one revolution
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeLiDARSliceCapTest, "RealisticSensors.CaptureTime.LiDARSliceCap", TestFlags)

bool FRSCaptureTimeLiDARSliceCapTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Rec(TEXT("rs_test_ctime_lidar"));

    ULiDARSensor* Lidar = NewObject<ULiDARSensor>(Fx.HostActor);
    Lidar->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Lidar->GetCommonSettings().Sinks = { Rec.Name, FName(RS::FileSinkName) };
    const FString OutDir = CaptureTimeTestDir(TEXT("LiDAR"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Lidar->GetCommonSettings().OutputPath = OutDir;
    Lidar->Outputs.Reset();                              // no point files; the metadata is the claim
    Lidar->ScanConfig.ScanMode = EScanMode::Rotating;
    Lidar->ScanConfig.RotationFrequency = 10.0f;         // one revolution = 0.1 s
    Lidar->ScanConfig.PointsPerSecond = 1000;
    Fx.HostActor->AddInstanceComponent(Lidar);
    Lidar->RegisterComponent();
    Lidar->InitializeSensor();

    // No interval (a session's first capture): a frame with a zero slice (LiDARZeroIntervalWritesEmptyFrame).
    TestTrue(TEXT("the first capture is written"),
        Lidar->PerformCapture(FSensorTimingInfo::AtCapture(0, 1.0, INDEX_NONE)));
    AddExpectedMessagePlain(TEXT("exceeds one slice"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    // 2 s since the previous capture = 20 revolutions; then 2 s again (the Warning is once).
    TestTrue(TEXT("a long interval still captures"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(1, 3.0, 1000000000LL)));
    TestTrue(TEXT("...and again"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(2, 5.0, 3000000000LL)));
    Lidar->GetFramePipelineForTest().FlushFrameWorker();   // deliver what is still in the frame worker

    const TArray<const FSensorOutputRecord*> Metas = Rec->Frames(Lidar->GetCommonSettings().MetadataSubfolder);
    if (TestEqual(TEXT("three frames"), Metas.Num(), 3))
    {
        for (const FSensorOutputRecord* M : Metas)
        {
            TSharedPtr<FJsonObject> Root;
            const TSharedPtr<FJsonObject>* L = nullptr;
            if (!TestTrue(TEXT("metadata parses"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(PayloadText(*M)), Root)
                    && Root.IsValid() && Root->TryGetObjectField(TEXT("lidar"), L)))
            {
                continue;
            }
            const double Span = (*L)->GetNumberField(TEXT("rotation_angle_end_deg")) - (*L)->GetNumberField(TEXT("rotation_angle_start_deg"));
            if (M->FrameNumber == 0)
            {
                TestEqual(TEXT("frame 0: no interval, a zero slice"), Span, 0.0, 1e-6);
            }
            else
            {
                TestEqual(FString::Printf(TEXT("frame %lld: the slice is ONE revolution, not 20"), M->FrameNumber), Span, 360.0, 1e-3);
            }
            TestEqual(FString::Printf(TEXT("frame %lld: an instant"), M->FrameNumber), M->CaptureStartNs, M->CaptureEndNs);
        }
    }
    Lidar->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------
// LiDAR: a capture with no interval is written, with zero points
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeLiDARZeroIntervalTest,
    "RealisticSensors.CaptureTime.LiDARZeroIntervalWritesEmptyFrame", TestFlags)

bool FRSCaptureTimeLiDARZeroIntervalTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Rec(TEXT("rs_test_ctime_lidar_zero"));

    ULiDARSensor* Lidar = NewObject<ULiDARSensor>(Fx.HostActor);
    Lidar->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Lidar->GetCommonSettings().Sinks = { Rec.Name, FName(RS::FileSinkName) };
    const FString OutDir = CaptureTimeTestDir(TEXT("LiDARZero"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Lidar->GetCommonSettings().OutputPath = OutDir;
    Lidar->Outputs.Reset();                              // every point-file format
    Lidar->Outputs.Add(FLiDAROutputConfig(true, TEXT("csv"), ELiDAROutputType::PointCloudCSV));
    Lidar->Outputs.Add(FLiDAROutputConfig(true, TEXT("bin"), ELiDAROutputType::PointCloudBin));
    Lidar->Outputs.Add(FLiDAROutputConfig(true, TEXT("label"), ELiDAROutputType::SemanticLabels));
    Lidar->bShowScanPreview = false;
    Lidar->ScanConfig.ScanMode = EScanMode::Rotating;
    Lidar->ScanConfig.RotationFrequency = 10.0f;
    Lidar->ScanConfig.PointsPerSecond = 1000;
    Fx.HostActor->AddInstanceComponent(Lidar);
    Lidar->RegisterComponent();
    static_cast<ISensorInterface*>(Lidar)->InitializeSensor();   // protected in the sensor, public in the interface

    // (frame, world seconds, the source's previous capture) — frames 0 and 2 have no interval.
    // Expected: frame 2's "no world time passed" Warning, the case this test is about (said once per session).
    AddExpectedMessagePlain(TEXT("has no points: no world time passed"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    TestTrue(TEXT("a session's first capture (no interval) reports captured"),
        Lidar->PerformCapture(FSensorTimingInfo::AtCapture(0, 1.0, INDEX_NONE)));
    TestEqual(TEXT("...with zero points"), Lidar->LastPointCount, 0);
    TestTrue(TEXT("a capture with an interval"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(1, 1.0625, 1000000000LL)));
    TestTrue(TEXT("a second capture at the same world time (no interval) reports captured"),
        Lidar->PerformCapture(FSensorTimingInfo::AtCapture(2, 1.0625, 1062500000LL)));
    TestEqual(TEXT("...with zero points"), Lidar->LastPointCount, 0);
    Lidar->GetFramePipelineForTest().FlushFrameWorker();   // deliver what is still in the frame worker
    TestEqual(TEXT("three frames exported"), Lidar->FramesExported, static_cast<int64>(3));
    FSensorExportUtils::FlushPendingExports(5.0f);

    const TArray<const FSensorOutputRecord*> Metas = Rec->Frames(Lidar->GetCommonSettings().MetadataSubfolder);
    if (TestEqual(TEXT("three metadata records"), Metas.Num(), 3))
    {
        double EndOfFrame1 = -1.0;
        for (const FSensorOutputRecord* M : Metas)
        {
            TSharedPtr<FJsonObject> Root;
            const TSharedPtr<FJsonObject>* L = nullptr;
            if (!TestTrue(TEXT("metadata parses"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(PayloadText(*M)), Root)
                    && Root.IsValid() && Root->TryGetObjectField(TEXT("lidar"), L)))
            {
                continue;
            }
            const double Start = (*L)->GetNumberField(TEXT("rotation_angle_start_deg"));
            const double End = (*L)->GetNumberField(TEXT("rotation_angle_end_deg"));
            if (M->FrameNumber == 1)
            {
                EndOfFrame1 = End;
                TestEqual(TEXT("frame 1: 0.0625 s at 10 Hz is 225 degrees"), End - Start, 225.0, 1e-3);
                continue;
            }
            TestEqual(FString::Printf(TEXT("frame %lld: point_count 0"), M->FrameNumber),
                static_cast<int32>((*L)->GetNumberField(TEXT("point_count"))), 0);
            TestEqual(FString::Printf(TEXT("frame %lld: a zero slice"), M->FrameNumber), End - Start, 0.0, 1e-6);
            TestFalse(FString::Printf(TEXT("frame %lld: no sweep completed"), M->FrameNumber), (*L)->GetBoolField(TEXT("sweep_complete")));
            if (M->FrameNumber == 2)
            {
                TestEqual(TEXT("frame 2: the scan did not advance (it starts where frame 1 ended)"),
                    FMath::Fmod(Start, 360.0), FMath::Fmod(EndOfFrame1, 360.0), 1e-3);
            }
            const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
            TestTrue(FString::Printf(TEXT("frame %lld: the metadata lists the three point files"), M->FrameNumber),
                Root->TryGetArrayField(TEXT("output_files"), Files) && Files->Num() == 3);
        }
    }
    for (const int32 Frame : { 0, 2 })
    {
        const FString Csv = Lidar->GetExportPath(TEXT("csv"), Frame, TEXT("csv"));
        TArray<FString> CsvLines;
        TestTrue(FString::Printf(TEXT("frame %d: the CSV is on disk"), Frame), FFileHelper::LoadFileToStringArray(CsvLines, *Csv));
        CsvLines.RemoveAll([](const FString& Line) { return Line.IsEmpty(); });
        TestTrue(FString::Printf(TEXT("frame %d: the CSV is its header and no point row (got %d lines)"), Frame, CsvLines.Num()),
            CsvLines.Num() == 1 && CsvLines[0].StartsWith(TEXT("x,y,z,")));
        TestEqual(FString::Printf(TEXT("frame %d: the .bin holds no point"), Frame),
            IFileManager::Get().FileSize(*Lidar->GetExportPath(TEXT("bin"), Frame, TEXT("bin"))), static_cast<int64>(0));
        TestEqual(FString::Printf(TEXT("frame %d: the .label holds no point"), Frame),
            IFileManager::Get().FileSize(*Lidar->GetExportPath(TEXT("label"), Frame, TEXT("label"))), static_cast<int64>(0));
    }
    static_cast<ISensorInterface*>(Lidar)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// LiDAR: a zero-point frame after the first is said once per session, and never dropped
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeLiDARZeroPointSaidTest,
    "RealisticSensors.CaptureTime.LiDARZeroPointFramesAreSaid", TestFlags)

bool FRSCaptureTimeLiDARZeroPointSaidTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Rec(TEXT("rs_test_ctime_lidar_said"));

    ULiDARSensor* Lidar = NewObject<ULiDARSensor>(Fx.HostActor);
    Lidar->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Lidar->GetCommonSettings().Sinks = { Rec.Name, FName(RS::FileSinkName) };
    const FString OutDir = CaptureTimeTestDir(TEXT("LiDARSaid"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Lidar->GetCommonSettings().OutputPath = OutDir;
    Lidar->Outputs.Reset();                              // no point files; the metadata is the claim
    Lidar->bShowScanPreview = false;
    Lidar->ScanConfig.ScanMode = EScanMode::Rotating;
    Lidar->ScanConfig.RotationFrequency = 10.0f;
    Lidar->ScanConfig.PointsPerSecond = 1000;            // one point needs 0.5 ms and more
    Fx.HostActor->AddInstanceComponent(Lidar);
    Lidar->RegisterComponent();
    ISensorInterface* Sensor = Lidar;                    // the lifecycle is protected in the sensor
    Sensor->InitializeSensor();

    // One Warning per SESSION, whatever the cause and however many such frames: two sessions below.
    AddExpectedMessagePlain(TEXT("has no points"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);

    // Session 1. Frame 0 has no interval: the declared warm-up, silent. Frame 1 is a slice.
    // Frames 2 and 3 repeat frame 1's world time (the Warning, once). Frame 4 is 0.25 ms later:
    // an interval, but too short for one point at 1000 points/s — written all the same.
    TestTrue(TEXT("frame 0 (first, no interval) is written"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(0, 1.0, INDEX_NONE)));
    TestTrue(TEXT("frame 1 (a slice) is written"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(1, 1.0625, 1000000000LL)));
    TestTrue(TEXT("frame 2 (same world time) is written"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(2, 1.0625, 1062500000LL)));
    TestTrue(TEXT("frame 3 (same world time again) is written"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(3, 1.0625, 1062500000LL)));
    TestTrue(TEXT("frame 4 (an interval too short for one point) is written, not dropped"),
        Lidar->PerformCapture(FSensorTimingInfo::AtCapture(4, 1.06275, 1062500000LL)));
    TestEqual(TEXT("...with zero points"), Lidar->LastPointCount, 0);
    Lidar->GetFramePipelineForTest().FlushFrameWorker();   // deliver what is still in the frame worker
    TestEqual(TEXT("five frames exported"), Lidar->FramesExported, static_cast<int64>(5));
    TestEqual(TEXT("five metadata records"), Rec->Frames(Lidar->GetCommonSettings().MetadataSubfolder).Num(), 5);

    // Session 2: its first frame is silent again, its second zero-interval frame is said again.
    Sensor->OnRecordingSessionStarted();
    TestTrue(TEXT("session 2, frame 0 is written"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(0, 2.0, INDEX_NONE)));
    TestTrue(TEXT("session 2, frame 1 (same world time) is written"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(1, 2.0, 2000000000LL)));
    Lidar->GetFramePipelineForTest().FlushFrameWorker();   // deliver what is still in the frame worker
    TestEqual(TEXT("seven metadata records in all"), Rec->Frames(Lidar->GetCommonSettings().MetadataSubfolder).Num(), 7);
    Sensor->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// LiDAR and IMU declare their warm-up in sensor_config, as the cameras do
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeNonCameraWarmupTest,
    "RealisticSensors.CaptureTime.NonCameraWarmupDeclared", TestFlags)

bool FRSCaptureTimeNonCameraWarmupTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Rec(TEXT("rs_test_ctime_warmup"));
    const FString OutDir = CaptureTimeTestDir(TEXT("NonCameraWarmup"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);

    // warmup_frames of one sensor_config text; -1 when it or either key is missing, -2 when
    // warmup_channels is not empty.
    auto WarmupFramesOf = [](const FString& ConfigText) -> int32
    {
        TSharedPtr<FJsonObject> Root;
        const TSharedPtr<FJsonObject>* Channels = nullptr;
        int32 Frames = -1;
        if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(ConfigText), Root) || !Root.IsValid()
            || !Root->TryGetNumberField(TEXT("warmup_frames"), Frames) || !Root->TryGetObjectField(TEXT("warmup_channels"), Channels))
        {
            return -1;
        }
        return (*Channels)->Values.Num() == 0 ? Frames : -2;
    };

    // warmup_frames of every sensor_config the sensor writes — at init, then restated at a session
    // start — joined with ","; "-1" for a config missing either key, "-2" when warmup_channels is
    // not empty.
    auto DeclaredWarmup = [&](USceneComponent* Comp, ISensorInterface* Sensor, const TCHAR* Leaf) -> FString
    {
        Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Sensor->GetCommonSettings().bExportConfigMetadata = true;
        Sensor->GetCommonSettings().Sinks = { Rec.Name };
        Sensor->GetCommonSettings().OutputPath = OutDir / Leaf;
        Fx.HostActor->AddInstanceComponent(Comp);
        Comp->RegisterComponent();
        Rec->Records.Reset();
        Sensor->InitializeSensor();
        Sensor->OnRecordingSessionStarted();     // the restated config (ISensorInterface's default)
        TArray<FString> Declared;
        for (const FSensorOutputRecord& R : Rec->Records)
        {
            if (!R.HasFrame() && R.FileStem == TEXT("sensor_config"))
            {
                Declared.Add(FString::FromInt(WarmupFramesOf(PayloadText(R))));
            }
        }
        Sensor->ShutdownSensor();
        return FString::Join(Declared, TEXT(","));
    };

    ULiDARSensor* Lidar = NewObject<ULiDARSensor>(Fx.HostActor);
    Lidar->Outputs.Reset();
    Lidar->bShowScanPreview = false;
    // A LiDAR's first frame has no interval and so no points (LiDARZeroIntervalWritesEmptyFrame).
    TestEqual(TEXT("LiDAR declares warmup_frames 1, at init and restated at session start"),
        DeclaredWarmup(Lidar, Lidar, TEXT("LiDAR")), FString(TEXT("1,1")));

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    // An IMU's accelerations need two prior samples (per-frame `warmup_complete`).
    TestEqual(TEXT("IMU declares warmup_frames 2, at init and restated at session start"),
        DeclaredWarmup(Imu, Imu, TEXT("IMU")), FString(TEXT("2,2")));

    UTestSensor* Plain = NewObject<UTestSensor>(Fx.HostActor);
    TestEqual(TEXT("a USensorBase sensor with no warm-up writes both keys, 0 / {}, both times"),
        DeclaredWarmup(Plain, Plain, TEXT("Plain")), FString(TEXT("0,0")));

    // The cube declares its (unmeasured) 0 through the same hook. Not initialized: that renders.
    {
        const ISensorInterface* Cube = NewObject<USceneCaptureCubeSensor>(Fx.HostActor);
        FSensorMetadataBuilder Builder;
        Cube->PopulateConfigMetadata(Builder);
        TestEqual(TEXT("the cube's config writes both keys, 0 / {}"), WarmupFramesOf(Builder.ToJSON()), 0);
    }

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// IMU: a synchronous capture leaves its row on disk
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeIMUSynchronousFlushTest,
    "RealisticSensors.CaptureTime.IMUSynchronousCaptureFlushesRow", TestFlags)

bool FRSCaptureTimeIMUSynchronousFlushTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Imu->GetCommonSettings().bExportFrameMetadata = false;
    const FString OutDir = CaptureTimeTestDir(TEXT("IMUSync"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Imu->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Imu->FlushInterval = 100;                       // the default: a buffered row waits 100 frames
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    static_cast<ISensorInterface*>(Imu)->InitializeSensor();   // protected in the sensor, public in the interface
    const FString Csv = OutDir / TEXT("imu_data.csv");

    // The CSV's lines as read back from disk (empty when there is no file).
    auto LinesOnDisk = [&Csv]()
    {
        FString Text;
        TArray<FString> Lines;
        if (FFileHelper::LoadFileToString(Text, *Csv)) { Text.ParseIntoArrayLines(Lines); }
        return Lines;
    };

    // Buffered (the request is not synchronous): nothing on disk yet.
    TestTrue(TEXT("a buffered capture is accepted"), Imu->PerformCapture(FSensorTimingInfo::AtCapture(0, 5.0, INDEX_NONE)));
    TestEqual(TEXT("a buffered capture leaves its row in memory (FlushInterval)"), LinesOnDisk().Num(), 0);

    // Synchronous: the row — and the buffered one before it — is on disk when the capture returns.
    FSensorTimingInfo Sync = FSensorTimingInfo::AtCapture(1, 5.125, 5000000000LL);
    Sync.bSynchronous = true;
    TestTrue(TEXT("a synchronous capture is accepted"), Imu->PerformCapture(Sync));
    TArray<FString> Lines = LinesOnDisk();
    if (TestEqual(TEXT("after a synchronous capture: the header and both rows are on disk"), Lines.Num(), 3))
    {
        TestTrue(TEXT("...the header first"), Lines[0].StartsWith(TEXT("capture_start_ns,capture_end_ns,")));
        TestTrue(FString::Printf(TEXT("...then the buffered row (got '%s')"), *Lines[1]), Lines[1].StartsWith(TEXT("5000000000,5000000000,")));
        TestTrue(FString::Printf(TEXT("...then this capture's row (got '%s')"), *Lines[2]), Lines[2].StartsWith(TEXT("5000000000,5125000000,")));
    }

    // Each synchronous capture appends its own row, once.
    Sync = FSensorTimingInfo::AtCapture(2, 5.25, 5125000000LL);
    Sync.bSynchronous = true;
    TestTrue(TEXT("a second synchronous capture is accepted"), Imu->PerformCapture(Sync));
    Lines = LinesOnDisk();
    if (TestEqual(TEXT("after the second: one more row, one header"), Lines.Num(), 4))
    {
        TestTrue(FString::Printf(TEXT("...the new row last (got '%s')"), *Lines[3]), Lines[3].StartsWith(TEXT("5125000000,5250000000,")));
    }
    static_cast<ISensorInterface*>(Imu)->ShutdownSensor();
    TestEqual(TEXT("shutdown adds nothing: every row was already written"), LinesOnDisk().Num(), 4);
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// IMU: per-frame warmup_complete agrees with the declared warmup_frames
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeIMUWarmupCompleteTest,
    "RealisticSensors.CaptureTime.IMUWarmupCompleteMatchesDeclaration", TestFlags)

bool FRSCaptureTimeIMUWarmupCompleteTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Rec(TEXT("rs_test_ctime_imu_warmup"));

    // The sensor moves with CONSTANT acceleration along X, so a full reading is recognisable: the
    // accelerometer's X is that acceleration, where a warm-up row has gravity alone (X = 0).
    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Imu->GetCommonSettings().bExportConfigMetadata = true;
    Imu->GetCommonSettings().Sinks = { Rec.Name, FName(RS::FileSinkName) };
    const FString OutDir = CaptureTimeTestDir(TEXT("IMUWarmup"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Imu->GetCommonSettings().OutputPath = OutDir;
    Imu->FlushInterval = 0;                          // the frame metadata is the claim
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    ISensorInterface* Sensor = Imu;                  // the lifecycle is protected in the sensor
    Sensor->InitializeSensor();

    int32 DeclaredFrames = -1;
    for (const FSensorOutputRecord& R : Rec->Records)
    {
        TSharedPtr<FJsonObject> Config;
        if (!R.HasFrame() && R.FileStem == TEXT("sensor_config")
            && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(PayloadText(R)), Config) && Config.IsValid())
        {
            Config->TryGetNumberField(TEXT("warmup_frames"), DeclaredFrames);
        }
    }
    if (!TestTrue(TEXT("precondition: the config declares a warm-up"), DeclaredFrames > 0)) { return false; }

    // x(t) = 0.5 a t^2 with a = 2 m/s^2, sampled every 0.125 s (dyadic: exact in ns).
    constexpr double Accel_mps2 = 2.0;
    constexpr double Dt = 0.125;
    constexpr int32 N = 5;
    int64 SourcePrev = INDEX_NONE;
    for (int32 i = 0; i < N; ++i)
    {
        const double T = Dt * i;
        Imu->SetWorldLocation(FVector(0.5 * Accel_mps2 * T * T * 100.0, 0.0, 0.0));   // m -> cm; the host has no root
        const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(i, 5.0 + T, SourcePrev);
        SourcePrev = Timing.CaptureEndNs;
        TestTrue(FString::Printf(TEXT("capture %d accepted"), i), Imu->PerformCapture(Timing));
    }

    const TArray<const FSensorOutputRecord*> Metas = Rec->Frames(Imu->GetCommonSettings().MetadataSubfolder);
    if (TestEqual(TEXT("one metadata record per capture"), Metas.Num(), N))
    {
        for (int32 i = 0; i < N; ++i)
        {
            TSharedPtr<FJsonObject> Meta;
            const TArray<TSharedPtr<FJsonValue>>* Acc = nullptr;
            bool bComplete = false;
            if (!TestTrue(FString::Printf(TEXT("frame %d: metadata parses"), i),
                    FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(PayloadText(*Metas[i])), Meta) && Meta.IsValid()
                        && Meta->TryGetBoolField(TEXT("warmup_complete"), bComplete)
                        && Meta->TryGetArrayField(TEXT("accelerometer"), Acc) && Acc->Num() == 3))
            {
                continue;
            }
            const double AccX = (*Acc)[0]->AsNumber();
            const bool bFullReading = FMath::IsNearlyEqual(AccX, Accel_mps2, 1e-3);
            // The truth first: which frames carry a real acceleration.
            TestEqual(FString::Printf(TEXT("frame %d: the accelerometer is a real finite difference only after the declared warm-up (x = %.4f)"), i, AccX),
                bFullReading, i >= DeclaredFrames);
            // The flag says exactly that.
            TestEqual(FString::Printf(TEXT("frame %d: warmup_complete"), i), bComplete, i >= DeclaredFrames);
        }
    }
    Sensor->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// sensor_config's warm-up declaration (ADR-0034 "Coverage")
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCaptureTimeWarmupAlwaysWrittenTest, "RealisticSensors.CaptureTime.WarmupAlwaysWritten", TestFlags)

bool FRSCaptureTimeWarmupAlwaysWrittenTest::RunTest(const FString& Parameters)
{
    auto Parse = [this](const FSensorWarmup& Warmup) -> TSharedPtr<FJsonObject>
    {
        FSensorMetadataBuilder Builder;
        Builder.SetWarmup(Warmup);
        TSharedPtr<FJsonObject> Obj;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Builder.ToJSON());
        TestTrue(TEXT("the declaration parses"), FJsonSerializer::Deserialize(Reader, Obj) && Obj.IsValid());
        return Obj;
    };

    // No warm-up: a writer never omits a field.
    if (const TSharedPtr<FJsonObject> None = Parse(FSensorWarmup()))
    {
        int32 Frames = -1;
        TestTrue(TEXT("warmup_frames present with no warm-up"), None->TryGetNumberField(TEXT("warmup_frames"), Frames));
        TestEqual(TEXT("warmup_frames is 0"), Frames, 0);
        const TSharedPtr<FJsonObject>* Channels = nullptr;
        TestTrue(TEXT("warmup_channels present with no warm-up"), None->TryGetObjectField(TEXT("warmup_channels"), Channels));
        TestEqual(TEXT("warmup_channels is {}"), Channels ? (*Channels)->Values.Num() : -1, 0);
    }

    // The thermal / segmentation shape: a channel widens Frames, a larger Frames stays.
    FSensorWarmup Seg;
    Seg.AddChannel(TEXT("instance"), 2);
    Seg.AddChannel(TEXT("ignored"), 0);
    TestEqual(TEXT("a channel widens warmup_frames"), Seg.Frames, 2);
    TestFalse(TEXT("a zero-frame channel is not declared"), Seg.Channels.Contains(TEXT("ignored")));
    FSensorWarmup Thermal;
    Thermal.Frames = 1;
    Thermal.AddChannel(TEXT("material_type"), 1);
    if (const TSharedPtr<FJsonObject> Obj = Parse(Thermal))
    {
        int32 Frames = -1, Mask = -1;
        const TSharedPtr<FJsonObject>* Channels = nullptr;
        Obj->TryGetNumberField(TEXT("warmup_frames"), Frames);
        TestEqual(TEXT("thermal warmup_frames"), Frames, 1);
        TestTrue(TEXT("thermal warmup_channels"), Obj->TryGetObjectField(TEXT("warmup_channels"), Channels) &&
                 (*Channels)->TryGetNumberField(TEXT("material_type"), Mask));
        TestEqual(TEXT("material_type frames"), Mask, 1);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
