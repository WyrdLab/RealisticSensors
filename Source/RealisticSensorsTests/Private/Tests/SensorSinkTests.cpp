// Tests for the output sink seam (ISensorSink / FSensorOutput::Emit / FFileSink).
//
// PURPOSE
// Every write the recorder makes is a record handed to a list of sinks resolved along the
// ESensorControlMode ladder. These tests are the fake-sink lane:
// a sink that records every Consume in memory — no disk and no renderer
// where the claim does not need one. The golden-output test (the testbed's stages/scripts/
// golden_output.py) is the other half: it holds the FILE sink's tree byte-identical.
//
//   Resolution          which list a sensor's record reaches, per control mode and fallback
//   EmptyListWarnsOnce  an empty list: nothing receives, one Warning naming the owner
//   FanOutSharesPayload two sinks, one payload allocation, pixels moved not copied
//   RecordsFromSegFrame a segmentation frame's records: channel set, dimensions, one stamp,
//                       each channel's pixel-encoding tag; and the file manifest follows the
//                       file sink
//   RecordsFromThermalFrame  each thermal output's pixel-encoding tag (°C vs unitless raw,
//                       norm16, grey, false colour); the host's RS_Name rides the record
//   RecordsFromSceneCapture  the RGB record's tag, LDR (Bgra8Color) and HDR EXR (FloatRgba)
//   RecordsFromDepthFrame    every image a depth sensor writes is a record — raw depth (FloatDepthCm),
//                       16-bit, 8-bit, colorized, RGB as PNG / JPG / EXR — with the channel, name,
//                       raster, tag, file encoding, capture time and camera its file was built from,
//                       and known pixels; a list without "files" writes no file
//   RecordsFromFlowFrame     the same for optical flow's raw EXR (FloatFlowPx: R = dx, G = dy) and
//                       colorized image; the Middlebury .flo is a data record with the encoder's bytes
//   LandedFrameCarriesItsOwnStamp  a depth / optical-flow frame whose readback lands ticks later is
//                       exported with ITS frame number, capture time and camera — the ones that
//                       travelled with its pixels — not the exporting tick's
//   EmittedRecordsAreSaidAtSessionEnd  what each sensor of a session handed to its sink list is
//                       one log line per sensor at the session's end, per output family —
//                       whatever the sinks did with it, an unregistered sink included
//   PathForAFileCreatesNothing  asking where a sensor's file would be creates no folder; the
//                       write does
//   RecordsFromLiDARFrame    a LiDAR frame's point files are data records — KITTI .bin, CSV,
//                       .label — with their tags and hand-computed bytes; a frame with no point
//                       still emits (and the file sink still writes) its empty .bin and .label
//   DeferredPayload...  a deferred payload is produced once, by its first reader, on that reader's
//                       thread: the file sink's export thread when no sink reads it on the game thread
//   RowsAsCsvText       a table's header and rows as text: integers, fixed-point floats with the
//                       column's decimals — the exact text the two CSV tables always had
//   RowsBecomeTheTableFile  the file sink keeps a table's file from Rows records alone, for any
//                       table: header, buffering, a synchronous record, the close, the account;
//                       a file is started once per running session and appended to after that
//   TableClaimsAreEachSessionsOwn  two sessions in one folder: one starting or ending does not
//                       make the other's replaced sensor start its file again
//   TableLeftOpenDoesNotOutliveItsSession  a table its emitter never closed is closed with its
//                       session — a row still buffered then is on disk when the end notification
//                       returns — or, with no end notification, by its owner's next session start;
//                       rows from outside the table's session start the file again
//   KeptRowsAreWrittenBeforeLaterRows  rows kept after a failed final write go out BEFORE the rows
//                       of a later open of the same file; a new session of their owner in the
//                       folder drops them, and the next open's account counts them
//   RowsFromIMU         an IMU capture is one row of typed values (no text), with the IMU's
//                       FlushInterval / MaxBufferedRows as file hints; the sensor closes its table
//                       at a session's end; rows_written is the file sink's account; no file
//                       without "files", the same CSV text with it; a row that does not fit its
//                       columns is not emitted and is counted in rows_dropped
//   RowsFromDVSDiagnostic  the DVS diagnostic log is rows of its own table: opened with a
//                       header-only record, one row per frame after the first
//   RecordsFromCubeFrame     a cube frame is six image records, one per face in the face's own
//                       channel, with no camera; a list without "files" writes no file
//   RecordsFromDVSFrame      the DVS's source RGB (one shared payload for every SourceRGB output)
//                       and event visualization are records carrying the frame's window and the
//                       camera it was CAPTURED with; its event file is a data record whose text is
//                       produced when first read
//   ImageRecordsCarryIntrinsics  thermal, RGB and segmentation image records carry the camera
//                       (projection, raster, pinhole) their sensor_config states, with no
//                       config record sent first; an orthographic camera carries no pinhole;
//                       one case is pinned to hand-computed numbers; a timing no capture
//                       stamped gives a record with no camera
//   (CameraSensor.)RecordCarriesCaptureTimeIntrinsics  the FOV changed between a frame's capture
//                       and its export: the record carries the camera the frame was captured with
//   SessionRecords      a world session's FrameCosts / TrackedActors: one stamp per frame
//   UnknownSinkName     an unknown name is an Error ONCE and the others still receive
//   SamePathWrites...   two queued writes of one path land in submission order
//   SynchronousWrite... a synchronous record keeps its file's order, queued before or after
//   SynchronousTimeout  a synchronous write stuck behind a blocked lane times out, writes once
//   ManifestEntry...    output_files entries are the pre-seam strings for any channel spelling
//   RefusingSink...     another sink's refusal is never a file failure or a file retry
//   ConfigRecordsGameViewport  every sensor_config.json carries `game_viewport`: null here, where
//                       the test world has no game viewport
//   ConfigGameViewportIsTheSessions  every config of a session records the size read at its first,
//                       segmentation's fresh session-end config included, though the viewport is
//                       gone by then (PIE stop); outside a session, a fresh read
//   ConfigRecordsMainViewportFromItsWorld  `main_viewport_rendered`: false when the sensor's world's
//                       game viewport skips the world render (whoever set the flag; rs.MainViewport.Render
//                       0 alone, with no viewport, records true), true otherwise: written always; a
//                       session's configs all record its opening state
//
// NOTE: the unknown-name Error is reported once per PROCESS (FSensorOutput keeps the set), so
// UnknownSinkName makes a fresh name per run and expects its Error exactly once.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Sink; Quit"

#include "Misc/AutomationTest.h"
#include <atomic>
#include <limits>
#include "../TestThermalFrames.h"
#include "../TestWorldHelpers.h"
#include "../TestThermalClock.h"
#include "../TestExportAccess.h"
#include "../TestLiDARSensor.h"
#include "../TestCameraSensor.h"
#include "../TestPolledSensors.h"
#include "../TestDvsGeneratorFakes.h"
#include "../TestSinkFakes.h"
#include "CameraSensors/DVS/DVSEventGenerator.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "CameraSensors/DepthSensor.h"
#include "CameraSensors/OpticalFlowSensor.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "CameraSensors/SceneCaptureSensor.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/RsNameRegistry.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorFileSink.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorOutput.h"
#include "Core/SensorSink.h"
#include "CameraSensors/DVS/DVSMath.h"
#include "InertialSensors/IMUSensor.h"
#include "LiDARSensors/LiDARSensor.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/Event.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTLS.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FString SinkTestDir()
    {
        return FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                               TEXT("RealisticSensorsTests"), TEXT("SinkTests"));
    }

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    /** A capture ending at EndNs whose START differs (a window 0.125 s long), so a record that
     *  copies the wrong field shows: every record must carry both, and its stamp is the END. */
    FSensorTimingInfo MakeTiming(int64 Frame, int64 EndNs)
    {
        FSensorTimingInfo Timing;
        Timing.FrameNumber = Frame;
        Timing.CaptureStartNs = EndNs - 125000000;
        Timing.CaptureEndNs = EndNs;
        Timing.IntervalNs = 125000000;
        return Timing;
    }

    /** Every log line while in scope — to assert a message did NOT appear (an expected-message
     *  count of 0 means "any number" to the automation framework, not "none"). */
    struct FLogCapture : public FOutputDevice
    {
        FLogCapture() { GLog->AddOutputDevice(this); }
        virtual ~FLogCapture() override { GLog->RemoveOutputDevice(this); }
        // NOTE: without this the redirector treats the device as BUFFERED: with the engine's
        // dedicated log thread, a line logged on the game thread reaches it later, after the
        // scope has closed — and a "did not appear" assertion passes whatever was logged.
        virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
        {
            FScopeLock Guard(&Lock);
            Lines.Add(V);
        }
        int32 Count(const FString& Needle)
        {
            FScopeLock Guard(&Lock);
            int32 N = 0;
            for (const FString& Line : Lines) { N += Line.Contains(Needle) ? 1 : 0; }
            return N;
        }
        FCriticalSection Lock;
        TArray<FString> Lines;
    };

    /** output_files of a frame-metadata JSON, as a set; Ok = false when it does not parse. */
    TSet<FString> ParseOutputFiles(const FString& Json, bool& bOk)
    {
        TSet<FString> Files;
        TSharedPtr<FJsonObject> Root;
        const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
        bOk = FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) && Root.IsValid()
            && Root->TryGetArrayField(TEXT("output_files"), Array);
        if (bOk)
        {
            for (const TSharedPtr<FJsonValue>& V : *Array) { Files.Add(V->AsString()); }
        }
        return Files;
    }

    FSensorOutputRecord TextRecord(ISensorInterface& Sensor, const TCHAR* Text)
    {
        return FSensorOutput::MakeFrameRecord(Sensor, MakeTiming(0, 1), TEXT("chan"), TEXT("txt"),
            FSensorPayload::MakeText(FString(Text)));
    }

    /** One image output of a sensor, as the file it used to write itself was built: the folder
     *  (channel) and extension of its path, and the encoder settings of its bytes. */
    struct FWantImage
    {
        const TCHAR* Channel;
        const TCHAR* Extension;
        ESensorRecordKind Kind;
        ESensorPixelEncoding Encoding;
        EImageExportFormat Format;
        int32 Quality;
    };

    /**
     * Records are exactly the images in Want, in that order, each carrying what the sensor's own
     * file write was made from: sensor, host and export folder; frame number and capture time;
     * channel, extension and so the path under the export folder; the W x H raster and a pixel
     * for each; the tag, the file format and quality; a queued (not synchronous) write; and the
     * frame's capture-time camera (Timing's) when bExpectCamera, none otherwise.
     */
    void CheckImageRecords(FAutomationTestBase& Test, const TCHAR* Pass, ISensorInterface& Sensor, const AActor* Host,
        const TArray<FSensorOutputRecord>& Records, TConstArrayView<FWantImage> Want, const FSensorTimingInfo& Timing,
        int32 W, int32 H, bool bExpectCamera)
    {
        if (!Test.TestEqual(FString::Printf(TEXT("[%s] one image record per output"), Pass), Records.Num(), Want.Num()))
        {
            for (const FSensorOutputRecord& R : Records)
            {
                Test.AddInfo(FString::Printf(TEXT("[%s] got %s"), Pass, *R.GetRelativeFilePath()));
            }
            return;
        }
        for (int32 i = 0; i < Want.Num(); ++i)
        {
            const FSensorOutputRecord& R = Records[i];
            const FWantImage& Wn = Want[i];
            const FString L = FString::Printf(TEXT("[%s] %s"), Pass, Wn.Channel);
            Test.TestEqual(L + TEXT(": channel"), R.Channel, FString(Wn.Channel));
            Test.TestTrue(L + TEXT(": a per-frame record has no file stem"), R.FileStem.IsEmpty());
            Test.TestEqual(L + TEXT(": extension"), R.Extension, FString(Wn.Extension));
            Test.TestEqual(L + TEXT(": the path under the export folder"), R.GetRelativeFilePath(),
                FString::Printf(TEXT("%s/%06lld.%s"), Wn.Channel, Timing.FrameNumber, Wn.Extension));
            Test.TestEqual(L + TEXT(": export folder"), R.ExportBasePath, Sensor.GetExportBasePath());
            Test.TestEqual(L + TEXT(": sensor"), R.SensorName, Sensor.GetSensorName());
            Test.TestEqual(L + TEXT(": host"), R.HostName, FRsNameRegistry::NameForLookup(Host));
            Test.TestEqual(L + TEXT(": frame number"), R.FrameNumber, Timing.FrameNumber);
            Test.TestEqual(L + TEXT(": the timing's capture start"), R.CaptureStartNs, Timing.CaptureStartNs);
            Test.TestEqual(L + TEXT(": THE frame's capture end (the join key)"), R.CaptureEndNs, Timing.CaptureEndNs);
            Test.TestTrue(L + TEXT(": payload kind"), R.GetKind() == Wn.Kind);
            Test.TestTrue(FString::Printf(TEXT("%s: pixel encoding tag (got %d)"), *L, static_cast<int32>(R.Encoding)),
                R.Encoding == Wn.Encoding);
            Test.TestTrue(L + TEXT(": the tag describes the payload's kind"), IsPixelEncodingOfKind(R.Encoding, R.GetKind()));
            Test.TestTrue(FString::Printf(TEXT("%s: file format (got %d)"), *L, static_cast<int32>(R.ImageFormat)),
                R.ImageFormat == Wn.Format);
            Test.TestEqual(L + TEXT(": quality"), R.Quality, Wn.Quality);
            Test.TestEqual(L + TEXT(": width"), R.Width, W);
            Test.TestEqual(L + TEXT(": height"), R.Height, H);
            Test.TestEqual(L + TEXT(": pixel count"), R.Payload->Num(), static_cast<int64>(W * H));
            Test.TestFalse(L + TEXT(": queued, as the direct write was"), R.bSynchronous);
            if (!bExpectCamera)
            {
                Test.TestFalse(L + TEXT(": carries no camera"), R.CameraIntrinsics.IsSet());
            }
            else if (Test.TestTrue(L + TEXT(": carries the frame's capture-time camera"),
                         R.CameraIntrinsics.IsSet() && Timing.CameraIntrinsics.IsSet()))
            {
                const FSensorCameraIntrinsics& C = R.CameraIntrinsics.GetValue();
                const FSensorCameraIntrinsics& T = Timing.CameraIntrinsics.GetValue();
                Test.TestTrue(FString::Printf(TEXT("%s: the camera is the timing's (fx %.17g against %.17g)"), *L, C.Fx, T.Fx),
                    C.Projection == T.Projection && C.ImageWidth == T.ImageWidth && C.ImageHeight == T.ImageHeight
                    && C.Fx == T.Fx && C.Fy == T.Fy && C.Cx == T.Cx && C.Cy == T.Cy);
                Test.TestTrue(L + TEXT(": the record's raster is the camera's"), C.ImageWidth == R.Width && C.ImageHeight == R.Height);
                Test.TestTrue(L + TEXT(": a real pinhole"), C.IsPinhole() && C.Fx > 0.0);
            }
        }
    }

    /** One per-frame data file of a sensor, as it was written: the folder and extension of its
     *  path, what its bytes are, and whether an empty one is still a file. */
    struct FWantData
    {
        const TCHAR* Channel;
        const TCHAR* Extension;
        ESensorRecordKind Kind;
        ESensorDataEncoding Encoding;
        bool bAllowEmpty;
    };

    /** R is the data record Wn describes, with what the sensor's own file write was made from. */
    void CheckDataRecord(FAutomationTestBase& Test, const TCHAR* Pass, ISensorInterface& Sensor, const AActor* Host,
        const FSensorOutputRecord& R, const FWantData& Wn, const FSensorTimingInfo& Timing)
    {
        const FString L = FString::Printf(TEXT("[%s] %s"), Pass, Wn.Channel);
        Test.TestEqual(L + TEXT(": channel"), R.Channel, FString(Wn.Channel));
        Test.TestTrue(L + TEXT(": a per-frame record has no file stem"), R.FileStem.IsEmpty());
        Test.TestEqual(L + TEXT(": the path under the export folder"), R.GetRelativeFilePath(),
            FString::Printf(TEXT("%s/%06lld.%s"), Wn.Channel, Timing.FrameNumber, Wn.Extension));
        Test.TestEqual(L + TEXT(": export folder"), R.ExportBasePath, Sensor.GetExportBasePath());
        Test.TestEqual(L + TEXT(": sensor"), R.SensorName, Sensor.GetSensorName());
        Test.TestEqual(L + TEXT(": host"), R.HostName, FRsNameRegistry::NameForLookup(Host));
        Test.TestEqual(L + TEXT(": frame number"), R.FrameNumber, Timing.FrameNumber);
        Test.TestEqual(L + TEXT(": the timing's capture start"), R.CaptureStartNs, Timing.CaptureStartNs);
        Test.TestEqual(L + TEXT(": THE frame's capture end (the join key)"), R.CaptureEndNs, Timing.CaptureEndNs);
        Test.TestTrue(L + TEXT(": payload kind"), R.GetKind() == Wn.Kind);
        Test.TestTrue(FString::Printf(TEXT("%s: data encoding tag (got %d)"), *L, static_cast<int32>(R.DataEncoding)),
            R.DataEncoding == Wn.Encoding);
        Test.TestTrue(L + TEXT(": the tag goes with the payload's kind"), IsDataEncodingOfKind(R.DataEncoding, R.GetKind()));
        Test.TestTrue(L + TEXT(": no pixel tag, no raster, no camera"), R.Encoding == ESensorPixelEncoding::None
            && R.Width == 0 && R.Height == 0 && !R.CameraIntrinsics.IsSet());
        Test.TestEqual(L + TEXT(": whether an empty payload is data"), R.bAllowEmpty, Wn.bAllowEmpty);
        Test.TestFalse(L + TEXT(": queued, as the direct write was"), R.bSynchronous);
    }

    /** Every file under Dir (none when it does not exist). */
    TArray<FString> FilesUnder(const FString& Dir)
    {
        TArray<FString> Found;
        IFileManager::Get().FindFilesRecursive(Found, *Dir, TEXT("*"), /*Files*/ true, /*Directories*/ false);
        return Found;
    }

    const FSensorOutputRecord* FindChannel(const TArray<FSensorOutputRecord>& Records, const TCHAR* Channel)
    {
        return Records.FindByPredicate([Channel](const FSensorOutputRecord& R) { return R.Channel == Channel; });
    }

    /** The image records among Records, in order (a frame's metadata record is not one). */
    TArray<FSensorOutputRecord> ImagesOf(const TArray<FSensorOutputRecord>& Records)
    {
        return Records.FilterByPredicate([](const FSensorOutputRecord& R)
        {
            return R.GetKind() == ESensorRecordKind::LdrImage || R.GetKind() == ESensorRecordKind::HdrImage;
        });
    }

    /** The `output_files` of the last frame metadata record in Records, relative to Sensor's export folder: what the
     *  "files" sink took of that frame, in output order; one entry "<no metadata>" when there is none. */
    TArray<FString> ManifestOf(const TArray<FSensorOutputRecord>& Records, ISensorInterface& Sensor)
    {
        TArray<FString> Out;
        const int32 Meta = Records.FindLastByPredicate([](const FSensorOutputRecord& R)
        {
            return R.HasFrame() && R.Extension == TEXT("json") && R.GetKind() == ESensorRecordKind::Text;
        });
        TSharedPtr<FJsonObject> Root;
        const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
        if (Meta == INDEX_NONE || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Records[Meta].Payload->GetText()), Root)
            || !Root.IsValid() || !Root->TryGetArrayField(TEXT("output_files"), Files))
        {
            return { TEXT("<no metadata>") };
        }
        for (const TSharedPtr<FJsonValue>& File : *Files)
        {
            FString Rel = File->AsString();
            Rel.RemoveFromStart(Sensor.GetExportBasePath() + TEXT("/"));
            Out.Add(Rel);
        }
        return Out;
    }

    /**
     * A DVS generator for a test with no renderer: a frame's batch can be polled once Latency
     * later frames were submitted, and FlushAllPending hands over everything (as the GPU
     * generator's flush does). A frame whose window is not empty carries two events: a positive
     * one at pixel (1, 1) and a negative one at (2, 3).
     */
    class FSinkTestDvsGenerator : public RealisticSensorsTests::FTestDvsGeneratorBase
    {
    public:
        explicit FSinkTestDvsGenerator(int32 InWidth, int32 InHeight) : Width(InWidth), Height(InHeight) {}

        int32 Width;
        int32 Height;
        int32 Latency = 1;
        int64 LastSubmitted = INDEX_NONE;
        TArray<FDVSEventBatch> InFlight;   // oldest first

        virtual bool ProcessFrame(UTextureRenderTarget2D*, int64 FrameNumber, int64 CaptureStartNs, int64 CaptureEndNs,
            const FTransform& CaptureTransform, bool) override
        {
            LastSubmitted = FrameNumber;
            FDVSEventBatch& B = AddBatch(InFlight, FrameNumber, CaptureStartNs, CaptureEndNs, CaptureTransform, Width, Height);
            if (CaptureEndNs > CaptureStartNs)
            {
                B.Add(1, 1, CaptureStartNs + 1, DVSPolarity::Positive);
                B.Add(2, 3, CaptureStartNs + 2, DVSPolarity::Negative);
            }
            return true;
        }
        virtual bool PollResults(FDVSEventBatch& OutBatch) override
        {
            if (!HasPendingResults()) { return false; }
            OutBatch = InFlight[0];
            InFlight.RemoveAt(0);
            return true;
        }
        virtual bool HasPendingResults() const override
        {
            return !InFlight.IsEmpty() && InFlight[0].FrameNumber + Latency <= LastSubmitted;
        }
        virtual int32 GetPendingCount() const override { return InFlight.Num(); }
        virtual int64 GetOldestPendingFrame() const override { return OldestFrameOf(InFlight); }
        virtual void FlushAllPending(TArray<FDVSEventBatch>& OutBatches) override
        {
            OutBatches = MoveTemp(InFlight);
            InFlight.Reset();
        }
        virtual void Reset() override { InFlight.Reset(); LastSubmitted = INDEX_NONE; }
        virtual EDVSProcessingMode GetProcessingMode() const override { return EDVSProcessingMode::GPU; }
        virtual int32 GetTypicalLatencyFrames() const override { return Latency; }
        virtual int32 GetMaxRequestsInFlight() const override { return 4; }
    };
}

// ----------------------------------------------------------------------------
// (a) Resolution per control mode, the fallback, and an empty list
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkResolutionTest,
    "RealisticSensors.Sink.Resolution",
    TestFlags)

bool FRSSinkResolutionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem missing on the transient test world."));
        return false;
    }

    TScopedSink<FRecordingSink> WorldSink(TEXT("rs_test_res_world"));
    TScopedSink<FRecordingSink> GroupSink(TEXT("rs_test_res_group"));
    TScopedSink<FRecordingSink> OwnSink(TEXT("rs_test_res_own"));
    WS->Sinks = { WorldSink.Name };
    Fx.Controller->Sinks = { GroupSink.Name };

    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Manual);
    Sensor->GetCommonSettings().Sinks = { OwnSink.Name };

    struct FCase { ESensorControlMode Mode; const TCHAR* Label; FRecordingSink* Expected; };
    const FCase Cases[] = {
        { ESensorControlMode::World,         TEXT("World"),         &*WorldSink },
        { ESensorControlMode::Group,         TEXT("Group"),         &*GroupSink },
        { ESensorControlMode::Manual,        TEXT("Manual"),        &*OwnSink },
    };
    for (const FCase& Case : Cases)
    {
        WorldSink->Records.Reset();
        GroupSink->Records.Reset();
        OwnSink->Records.Reset();

        Sensor->GetCommonSettings().ControlMode = Case.Mode;
        const FSensorEmitResult Result = FSensorOutput::Emit(*Sensor, TextRecord(*Sensor, Case.Label));

        TestEqual(FString::Printf(TEXT("%s: the resolved sink got the record"), Case.Label),
            Case.Expected->Records.Num(), 1);
        TestEqual(FString::Printf(TEXT("%s: no other sink got it"), Case.Label),
            WorldSink->Records.Num() + GroupSink->Records.Num() + OwnSink->Records.Num(), 1);
        TestTrue(FString::Printf(TEXT("%s: the result names it"), Case.Label),
            Result.WasAcceptedBy(Case.Expected->Name) && Result.Accepted.Num() == 1 && Result.AllAccepted());
    }

    // Group with no controller up the ladder: the sensor's own list applies.
    {
        AActor* Bare = Fx.World->SpawnActor<AActor>();
        UTestSensor* Orphan = NewObject<UTestSensor>(Bare);
        Orphan->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        Orphan->GetCommonSettings().Sinks = { OwnSink.Name };
        Bare->AddInstanceComponent(Orphan);
        Orphan->RegisterComponent();

        OwnSink->Records.Reset();
        GroupSink->Records.Reset();
        FSensorOutput::Emit(*Orphan, TextRecord(*Orphan, TEXT("orphan")));
        TestEqual(TEXT("Group without a controller: the sensor's own list"), OwnSink->Records.Num(), 1);
        TestEqual(TEXT("Group without a controller: not some other controller's"), GroupSink->Records.Num(), 0);
    }

    // A world WITHOUT the sensor world subsystem (not a game world): World falls back to the
    // sensor's own list, not to a controller on its actor.
    {
        UWorld* EditorWorld = UWorld::CreateWorld(EWorldType::EditorPreview, /*bInformEngineOfWorld*/ false);
        if (TestNotNull(TEXT("precondition: an editor-preview world"), EditorWorld)
            && TestNull(TEXT("precondition: it has no sensor world subsystem"),
                   EditorWorld->GetSubsystem<USensorWorldSubsystem>()))
        {
            AActor* Host = EditorWorld->SpawnActor<AActor>();
            USensorController* Ctrl = NewObject<USensorController>(Host);
            Ctrl->Sinks = { GroupSink.Name };
            Host->AddInstanceComponent(Ctrl);
            Ctrl->RegisterComponent();
            UTestSensor* Lone = NewObject<UTestSensor>(Host);
            Lone->GetCommonSettings().Sinks = { OwnSink.Name };
            Host->AddInstanceComponent(Lone);
            Lone->RegisterComponent();

            OwnSink->Records.Reset();
            GroupSink->Records.Reset();
            Lone->GetCommonSettings().ControlMode = ESensorControlMode::World;
            FSensorOutput::Emit(*Lone, TextRecord(*Lone, TEXT("world, no subsystem")));
            TestTrue(TEXT("World without a subsystem: the sensor's own list"),
                OwnSink->Records.Num() == 1 && GroupSink->Records.Num() == 0);
        }
        if (EditorWorld)
        {
            EditorWorld->DestroyWorld(false);
            RealisticSensorsTests::FreeDestroyedTestWorlds();
        }
    }

    // The default everywhere is the file sink.
    {
        const FName Files(RS::FileSinkName);
        TestTrue(TEXT("the file sink is registered at module startup"), FSensorSinkRegistry::Get().IsRegistered(Files));
        TestTrue(TEXT("FSensorCommonSettings defaults to {files}"),
            FSensorCommonSettings().Sinks == TArray<FName>{ Files });
        TestTrue(TEXT("USensorController defaults to {files}"),
            GetDefault<USensorController>()->Sinks == TArray<FName>{ Files });
        // The CODE default: the CDO carries whatever the project's ini set (Sinks is Config).
        TestTrue(TEXT("USensorWorldSubsystem's code default is {files}"),
            USensorWorldSubsystem::GetCodeDefaultSinks() == TArray<FName>{ Files });
    }
    return true;
}

// ----------------------------------------------------------------------------
// (a) An empty list: legal, nothing receives, one Warning naming the owner
// ----------------------------------------------------------------------------
//
// Its own test on purpose: the framework checks expected-message counts only for a test with
// no other error (AutomationTest.cpp: `!HasAnyErrors() && HasMetExpectedMessages()`), so a
// failure elsewhere in a shared test would hide a missing Warning.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkEmptyListTest,
    "RealisticSensors.Sink.EmptyListWarnsOnce",
    TestFlags)

bool FRSSinkEmptyListTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Other(TEXT("rs_test_empty_other"));
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Manual);
    Sensor->GetCommonSettings().Sinks.Reset();

    AddExpectedMessagePlain(FString::Printf(TEXT("%s lists no sinks"), *Sensor->GetPathName()),
        ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

    FSensorEmitResult Result;
    for (int32 i = 0; i < 3; ++i)
    {
        Result = FSensorOutput::Emit(*Sensor, TextRecord(*Sensor, TEXT("empty")));
    }
    TestEqual(TEXT("empty list: no sink received anything"), Other->Records.Num(), 0);
    TestTrue(TEXT("empty list: nothing accepted, nothing refused"),
        Result.Accepted.Num() == 0 && Result.Refused.Num() == 0 && Result.AllAccepted());
    return true;
}

// ----------------------------------------------------------------------------
// (b) Fan-out to two sinks shares ONE payload; the pixels were moved in, not copied
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkFanOutTest,
    "RealisticSensors.Sink.FanOutSharesPayload",
    TestFlags)

bool FRSSinkFanOutTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> A(TEXT("rs_test_fan_a"));
    TScopedSink<FRecordingSink> B(TEXT("rs_test_fan_b"));

    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Manual);
    Sensor->GetCommonSettings().Sinks = { A.Name, B.Name };

    constexpr int32 W = 64, H = 48;
    TArray<FColor> Pixels;
    Pixels.Init(FColor(10, 20, 30, 255), W * H);
    const FColor* const SourceData = Pixels.GetData();

    const FSensorPayloadRef Payload = FSensorPayload::MakeLdr(MoveTemp(Pixels));
    TestTrue(TEXT("MakeLdr MOVED the array (same allocation)"), Payload->GetLdr().GetData() == SourceData);

    const FSensorOutputRecord Record = FSensorOutput::MakeFrameImageRecord(
        *Sensor, MakeTiming(3, 1000), TEXT("rgb"), TEXT("png"), Payload, W, H, ESensorPixelEncoding::Bgra8Color);
    const FSensorEmitResult Result = FSensorOutput::Emit(*Sensor, Record);

    if (!TestEqual(TEXT("A got one record"), A->Records.Num(), 1) || !TestEqual(TEXT("B got one record"), B->Records.Num(), 1))
    {
        return false;
    }
    const FSensorPayload* const Shared = &Payload.Get();
    TestTrue(TEXT("A holds THE payload"), A->Records[0].Payload.Get() == Shared);
    TestTrue(TEXT("B holds THE payload"), B->Records[0].Payload.Get() == Shared);
    TestTrue(TEXT("...and the pixels are still the source allocation"),
        A->Records[0].Payload->GetLdr().GetData() == SourceData && B->Records[0].Payload->GetLdr().GetData() == SourceData);
    TestTrue(TEXT("both accepted, in list order"),
        Result.Accepted.Num() == 2 && Result.Accepted[0] == A.Name && Result.Accepted[1] == B.Name);
    return true;
}

// ----------------------------------------------------------------------------
// (c) Records from a segmentation frame: channel set, dimensions, one stamp
// ----------------------------------------------------------------------------
//
// Drives the seg sensor's frame computing (ComputeFrame, what its frame worker runs) over a made-up class pass and
// delivers the result as a gathered frame is (its images, then its metadata): under -nullrhi nothing renders, so
// nothing reads back. The sensor is started (one of the world's instance readers) and its frame drawn once, so its
// instance image comes from the class pass and no second picture is waited for. Two passes: the fake alone (no
// file sink listed, so the frame's file manifest must be EMPTY — output_files is a file-mode notion), then fake +
// files (the manifest lists exactly the files the file sink took, and they land on disk).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkSegFrameRecordsTest,
    "RealisticSensors.Sink.RecordsFromSegFrame",
    TestFlags)

bool FRSSinkSegFrameRecordsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg"));

    constexpr int32 W = 64, H = 32;   // not square: a swapped width/height shows
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Seg->Config.bEnableInstanceOutput = true;
    Seg->ImageWidth = W;
    Seg->ImageHeight = H;
    const FString OutDir = SinkTestDir() / TEXT("SegFrame");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Seg->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    // Started: one of the world's instance readers, so its frames are drawn once with instances (RS ADR-0052) and
    // carry an instance image, with no second picture to land.
    static_cast<ISensorInterface*>(Seg)->InitializeSensor();

    // One frame: its capture-time copies recorded from the sensor now, its computing over a class pass of stencil 7,
    // and its delivery (images, then metadata).
    auto ComputeAndDeliver = [&](const FSensorTimingInfo& Timing)
    {
        TArray<FLinearColor> ClassPass;
        ClassPass.Init(FLinearColor(7.0f / 255.0f, 0.0f, 0.0f, 1.0f), W * H);
        Seg->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);
        FSensorFrameOutput Output;
        if (TestTrue(TEXT("the frame was computed"), Seg->ComputeCapturedFrameForTest(Timing.FrameNumber, Timing,
            RealisticSensorsTests::MakeHdr16ReadbackFrame(ClassPass, W, H), Output)))
        {
            Seg->GetFramePipelineForTest().DeliverCapturedFrameForTest(Timing.FrameNumber, MoveTemp(Output));
        }
    };
    // The frame's file manifest: its metadata record's output_files.
    auto ManifestOf = [&](const TArray<FSensorOutputRecord>& Records, bool& bOk)
    {
        bOk = false;
        for (const FSensorOutputRecord& R : Records)
        {
            if (R.Channel == Seg->GetCommonSettings().MetadataSubfolder)
            {
                return ParseOutputFiles(R.Payload->GetText(), bOk);
            }
        }
        return TSet<FString>();
    };

    const TSet<FString> ExpectedImageChannels = { TEXT("raw"), TEXT("raw_colorized"), TEXT("raw_instance") };
    // What each channel's pixels MEAN (the tag a re-encoding sink maps by, never the channel name).
    const TMap<FString, ESensorPixelEncoding> ExpectedEncodings = {
        { TEXT("raw"),           ESensorPixelEncoding::SegClassId },
        { TEXT("raw_colorized"), ESensorPixelEncoding::Bgra8FalseColor },
        { TEXT("raw_instance"),  ESensorPixelEncoding::SegInstanceId },
    };
    const FString MetaChannel = Seg->GetCommonSettings().MetadataSubfolder;

    auto CheckFrame = [&](const TCHAR* Pass, const FSensorTimingInfo& Timing, const TArray<FSensorOutputRecord>& Records)
    {
        TSet<FString> Channels;
        for (const FSensorOutputRecord& R : Records)
        {
            Channels.Add(R.Channel);
            TestEqual(FString::Printf(TEXT("[%s] %s: frame number"), Pass, *R.Channel), R.FrameNumber, Timing.FrameNumber);
            TestEqual(FString::Printf(TEXT("[%s] %s: the timing's capture start"), Pass, *R.Channel),
                R.CaptureStartNs, Timing.CaptureStartNs);
            TestEqual(FString::Printf(TEXT("[%s] %s: THE frame's capture end (the join key)"), Pass, *R.Channel),
                R.CaptureEndNs, Timing.CaptureEndNs);
            TestEqual(FString::Printf(TEXT("[%s] %s: sensor"), Pass, *R.Channel), R.SensorName, Seg->GetSensorName());
            TestEqual(FString::Printf(TEXT("[%s] %s: host"), Pass, *R.Channel), R.HostName,
                FRsNameRegistry::NameForLookup(Fx.HostActor));
            TestEqual(FString::Printf(TEXT("[%s] %s: export folder"), Pass, *R.Channel), R.ExportBasePath, OutDir);
            TestEqual(FString::Printf(TEXT("[%s] %s: an untagged host is its full FName"), Pass, *R.Channel), R.HostName,
                Fx.HostActor->GetName());
            if (R.Channel == MetaChannel)
            {
                TestTrue(FString::Printf(TEXT("[%s] metadata is text"), Pass), R.GetKind() == ESensorRecordKind::Text);
                TestTrue(FString::Printf(TEXT("[%s] metadata carries no pixel encoding"), Pass),
                    R.Encoding == ESensorPixelEncoding::None);
                continue;
            }
            const ESensorPixelEncoding* Want = ExpectedEncodings.Find(R.Channel);
            TestTrue(FString::Printf(TEXT("[%s] %s: pixel encoding tag (got %d)"), Pass, *R.Channel, static_cast<int32>(R.Encoding)),
                Want && R.Encoding == *Want);
            TestTrue(FString::Printf(TEXT("[%s] %s is an LDR image"), Pass, *R.Channel), R.GetKind() == ESensorRecordKind::LdrImage);
            TestEqual(FString::Printf(TEXT("[%s] %s: width"), Pass, *R.Channel), R.Width, W);
            TestEqual(FString::Printf(TEXT("[%s] %s: height"), Pass, *R.Channel), R.Height, H);
            TestEqual(FString::Printf(TEXT("[%s] %s: pixel count"), Pass, *R.Channel), R.Payload->Num(), static_cast<int64>(W * H));
        }
        TSet<FString> Expected = ExpectedImageChannels;
        Expected.Add(MetaChannel);
        TestTrue(FString::Printf(TEXT("[%s] channel set is exactly raw, raw_colorized, raw_instance, metadata (got %d records)"),
            Pass, Records.Num()), Channels.Num() == Records.Num() && Channels.Difference(Expected).Num() == 0
                && Expected.Difference(Channels).Num() == 0);
    };

    // Pass 1: the fake alone.
    {
        Seg->GetCommonSettings().Sinks = { Fake.Name };
        const FSensorTimingInfo Timing = MakeTiming(7, 7000000123);
        ComputeAndDeliver(Timing);

        CheckFrame(TEXT("fake"), Timing, Fake->Records);
        bool bOk = false;
        const TSet<FString> Listed = ManifestOf(Fake->Records, bOk);
        TestTrue(TEXT("[fake] no file sink listed: the metadata record's output_files parses and is empty"), bOk && Listed.Num() == 0);
    }

    // Pass 2: fake + files. The manifest is what the file sink took, and it is on disk.
    {
        Fake->Records.Reset();
        Seg->GetCommonSettings().Sinks = { Fake.Name, FName(RS::FileSinkName) };
        const FSensorTimingInfo Timing = MakeTiming(8, 8000000456);
        ComputeAndDeliver(Timing);

        CheckFrame(TEXT("fake+files"), Timing, Fake->Records);
        bool bManifestOk = false;
        const TSet<FString> Got = ManifestOf(Fake->Records, bManifestOk);
        const TArray<FString> Manifest = Got.Array();
        const TSet<FString> Want = { TEXT("raw/000008.png"), TEXT("raw_colorized/000008.png"), TEXT("raw_instance/000008.png") };
        TestTrue(FString::Printf(TEXT("[fake+files] the manifest lists the three channel files (got: %s)"),
            *FString::Join(Manifest, TEXT(", "))), bManifestOk && Got.Num() == 3 && Got.Difference(Want).Num() == 0);

        TestTrue(TEXT("[fake+files] the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        for (const FString& Rel : Want)
        {
            TestTrue(FString::Printf(TEXT("[fake+files] %s is on disk"), *Rel), FPaths::FileExists(OutDir / Rel));
        }
        FString MetadataText;
        FFileHelper::LoadFileToString(MetadataText, *(OutDir / MetaChannel / TEXT("000008.json")));
        bool bOk = false;
        const TSet<FString> Listed = ParseOutputFiles(MetadataText, bOk);
        TestTrue(FString::Printf(TEXT("[fake+files] the metadata on disk lists exactly the three channel files, "
                                      "relative (got: %s)"), *FString::Join(Listed.Array(), TEXT(", "))),
            bOk && Listed.Num() == Want.Num() && Listed.Difference(Want).Num() == 0);
    }

    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    TestTrue(TEXT("the queue drained after the shutdown's files"), FSensorExportUtils::FlushPendingExports(10.0f));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (c2) A thermal frame's records: what each channel's pixels MEAN
// ----------------------------------------------------------------------------
//
// The tag is what a re-encoding sink (the ROS sink) maps by. A thermal EXR is °C only for the
// temperature channels; a debug EXR of emissivity is the same RGBA32F payload with another unit.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkThermalFrameRecordsTest,
    "RealisticSensors.Sink.RecordsFromThermalFrame",
    TestFlags)

bool FRSSinkThermalFrameRecordsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_thermal"));
    Fx.HostActor->Tags.Add(FName(TEXT("RS_Name:Rig_1")));

    AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
    constexpr int32 W = 8, H = 4;
    UTestQueuedThermalSensor* Thermal = NewObject<UTestQueuedThermalSensor>(Fx.HostActor);
    Thermal->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Thermal->GetCommonSettings().Sinks = { Fake.Name };
    Thermal->GetCommonSettings().OutputPath = SinkTestDir() / TEXT("ThermalFrame");   // absolute; never written
    Thermal->ImageWidth = W;
    Thermal->ImageHeight = H;
    Thermal->GetCommonSettings().bExportFrameMetadata = false;   // the image records alone
    Thermal->Config.SourceMode = EThermalSourceMode::Material;
    Thermal->Config.bExportAllDebugChannels = false;
    TArray<FLinearColor> Pixels;
    Pixels.Init(RealisticSensorsTests::ThermalSurfacePixel(21.5f, 0.9f), W * H);

    auto Out = [](const TCHAR* Sub, EThermalOutputType Type, EThermalDebugChannel Channel)
    {
        FThermalOutputConfig Cfg(true, Sub, Type);
        Cfg.DebugChannel = Channel;
        return Cfg;
    };
    Thermal->Outputs = {
        Out(TEXT("raw"),           EThermalOutputType::TemperatureRawEXR, EThermalDebugChannel::ApparentTemperature),
        Out(TEXT("measured"),      EThermalOutputType::TemperatureRawEXR, EThermalDebugChannel::MeasuredTemperature),
        Out(TEXT("emissivity"),    EThermalOutputType::TemperatureRawEXR, EThermalDebugChannel::Emissivity),
        Out(TEXT("norm16"),        EThermalOutputType::TemperatureNorm16, EThermalDebugChannel::ApparentTemperature),
        Out(TEXT("gray8"),         EThermalOutputType::Grayscale8,        EThermalDebugChannel::ApparentTemperature),
        Out(TEXT("raw_colorized"), EThermalOutputType::Colorized,         EThermalDebugChannel::ApparentTemperature),
    };
    const TMap<FString, ESensorPixelEncoding> Want = {
        { TEXT("raw"),           ESensorPixelEncoding::FloatCelsius },
        { TEXT("measured"),      ESensorPixelEncoding::FloatCelsius },
        { TEXT("emissivity"),    ESensorPixelEncoding::FloatScalar },
        { TEXT("norm16"),        ESensorPixelEncoding::Norm16RG },
        { TEXT("gray8"),         ESensorPixelEncoding::Gray8 },
        { TEXT("raw_colorized"), ESensorPixelEncoding::Bgra8FalseColor },
    };

    const FSensorTimingInfo Timing = MakeTiming(4, 4000000321);
    RealisticSensorsTests::DeliverThermalFrame(*Thermal, RealisticSensorsTests::MakeThermalFrame(*Thermal, Timing, Pixels, W, H));

    TSet<FString> Channels;
    for (const FSensorOutputRecord& R : Fake->Records)
    {
        Channels.Add(R.Channel);
        const ESensorPixelEncoding* E = Want.Find(R.Channel);
        TestTrue(FString::Printf(TEXT("%s: pixel encoding tag (got %d)"), *R.Channel, static_cast<int32>(R.Encoding)),
            E && R.Encoding == *E);
        TestTrue(FString::Printf(TEXT("%s: the tag describes the payload's kind"), *R.Channel),
            IsPixelEncodingOfKind(R.Encoding, R.GetKind()));
        TestEqual(FString::Printf(TEXT("%s: the timing's capture start"), *R.Channel), R.CaptureStartNs, Timing.CaptureStartNs);
        TestEqual(FString::Printf(TEXT("%s: THE frame's capture end (the join key)"), *R.Channel), R.CaptureEndNs, Timing.CaptureEndNs);
        TestEqual(FString::Printf(TEXT("%s: the host's RS_Name is its HostName"), *R.Channel), R.HostName, FString(TEXT("Rig_1")));
    }
    TestEqual(TEXT("one record per configured output"), Fake->Records.Num(), Want.Num());
    TestEqual(TEXT("every configured channel emitted"), Channels.Num(), Want.Num());
    return true;
}

// ----------------------------------------------------------------------------
// (c2b) The thermal per-pixel export loops run in parallel chunks: every pixel,
//       the partial LAST chunk included, must equal the serial per-pixel function.
// ----------------------------------------------------------------------------
// 181 x 97 = 17,557 px = one full 16,384-px chunk + a partial one of 1,173. A chunking error (an
// off-by-one bound, a chunk skipped, a pixel written from its neighbour) shows as a mismatch; the
// field carries NaNs and out-of-window values so every branch of each encoder is exercised.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkThermalPixelLoopsPartialChunkTest,
    "RealisticSensors.Sink.ThermalPixelLoopsPartialChunk",
    TestFlags)

bool FRSSinkThermalPixelLoopsPartialChunkTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_thermal_chunks"));

    constexpr int32 W = 181, H = 97, N = W * H;
    static_assert(N % 16384 != 0, "the image must end in a PARTIAL chunk");
    AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
    UTestQueuedThermalSensor* Thermal = NewObject<UTestQueuedThermalSensor>(Fx.HostActor);
    Thermal->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Thermal->GetCommonSettings().Sinks = { Fake.Name };
    Thermal->GetCommonSettings().OutputPath = SinkTestDir() / TEXT("ThermalChunks");   // absolute; never written
    Thermal->ImageWidth = W;
    Thermal->ImageHeight = H;
    Thermal->GetCommonSettings().bExportFrameMetadata = false;   // the image records alone
    Thermal->Config.SourceMode = EThermalSourceMode::Material;
    Thermal->Config.bExportAllDebugChannels = false;
    Thermal->Config.ColorPalette = EThermalColorPalette::Rainbow;   // the HSV path, M1's palette

    // A ramp from -30 to +80 C across the image (past both ends of the default -10..50 window), a
    // NaN every 97th pixel, and the LAST pixel distinct from its neighbour. Emissivity 1: a black body's apparent
    // temperature is its surface temperature, to the round trip through T^4.
    TArray<float> Ramp;
    Ramp.SetNumUninitialized(N);
    for (int32 i = 0; i < N; ++i)
    {
        Ramp[i] = (i % 97 == 13) ? std::numeric_limits<float>::quiet_NaN()
                              : -30.0f + 110.0f * static_cast<float>(i) / static_cast<float>(N - 1);
    }
    Ramp[N - 1] = 42.25f;
    TArray<FLinearColor> Pixels;
    for (const float Value : Ramp) { Pixels.Add(RealisticSensorsTests::ThermalSurfacePixel(Value)); }

    auto Out = [](const TCHAR* Sub, EThermalOutputType Type)
    {
        FThermalOutputConfig Cfg(true, Sub, Type);
        Cfg.DebugChannel = EThermalDebugChannel::ApparentTemperature;
        return Cfg;
    };
    Thermal->Outputs = {
        Out(TEXT("raw"),       EThermalOutputType::TemperatureRawEXR),
        Out(TEXT("norm16"),    EThermalOutputType::TemperatureNorm16),
        Out(TEXT("gray8"),     EThermalOutputType::Grayscale8),
        Out(TEXT("colorized"), EThermalOutputType::Colorized),
    };
    RS::Thermal::FFrameInput In = RealisticSensorsTests::MakeThermalFrame(*Thermal, MakeTiming(7, 7000000123), Pixels, W, H);
    In.bVisualize = true;
    const FThermalFrameSettings Settings = In.Settings;
    FSensorFrameOutput Computed = RS::Thermal::ComputeFrame(MoveTemp(In));
    const TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> LiveView = Computed.Visualization;
    RealisticSensorsTests::DeliverAsCapturedFrame(*Thermal, 7, MoveTemp(Computed));

    // The field the other images encode is the raw image's, checked against the ramp below: each pixel its own.
    TArray<float> T;
    if (const FSensorOutputRecord* Raw = Fake->Records.FindByPredicate([](const FSensorOutputRecord& R) { return R.Channel == TEXT("raw"); }))
    {
        for (const FLinearColor& Px : Raw->Payload->GetHdr()) { T.Add(Px.R); }
    }
    if (!TestEqual(TEXT("the raw image holds one value per pixel"), T.Num(), N)) { return false; }

    float MinV = 0.0f, MaxV = 1.0f;
    RS::Thermal::GetDisplayRange(EThermalDebugChannel::ApparentTemperature, T, Settings, MinV, MaxV);
    TestTrue(TEXT("precondition: the default Manual window"), MinV == -10.0f && MaxV == 50.0f);
    const auto ColorOf = [&](float Value) { return RS::Thermal::ValueToColor(Value, MinV, MaxV, Settings.ColorPalette, Settings.bInvertPolarity); };

    // The serial reference: the same per-pixel expression each encoding evaluates.
    auto WantLdr = [&](const FString& Channel, int32 i) -> FColor
    {
        if (Channel == TEXT("colorized")) { return ColorOf(T[i]); }
        if (FMath::IsNaN(T[i])) { return FColor(0, 0, 0, 255); }
        if (Channel == TEXT("norm16"))
        {
            const uint16 V16 = static_cast<uint16>(RS::Thermal::NormalizeValue(T[i], MinV, MaxV) * 65535.0f);
            return FColor((V16 >> 8) & 0xFF, V16 & 0xFF, 0, 255);
        }
        const uint8 V8 = static_cast<uint8>(RS::Thermal::NormalizeValue(T[i], MinV, MaxV) * 255.0f);
        return FColor(V8, V8, V8, 255);
    };

    TSet<FString> Seen;
    for (const FSensorOutputRecord& R : Fake->Records)
    {
        Seen.Add(R.Channel);
        int32 Bad = 0, FirstBad = INDEX_NONE;
        if (!R.Payload) { AddError(FString::Printf(TEXT("%s: no payload"), *R.Channel)); continue; }
        if (R.Channel == TEXT("raw"))
        {
            const TArray<FLinearColor>& Px = R.Payload->GetHdr();
            if (!TestEqual(TEXT("raw: one pixel per field value"), Px.Num(), N)) { continue; }
            for (int32 i = 0; i < N; ++i)
            {
                const FLinearColor Want(T[i], T[i], T[i], 1.0f);
                const bool bOwnValue = FMath::IsNaN(Ramp[i]) ? FMath::IsNaN(T[i]) : FMath::Abs(T[i] - Ramp[i]) < 1e-3f;   // the ramp's step is 6e-3
                if (!bOwnValue || FMemory::Memcmp(&Px[i], &Want, sizeof(FLinearColor)) != 0)   // bitwise: NaN == NaN
                {
                    if (Bad++ == 0) { FirstBad = i; }
                }
            }
        }
        else
        {
            const TArray<FColor>& Px = R.Payload->GetLdr();
            if (!TestEqual(FString::Printf(TEXT("%s: one pixel per field value"), *R.Channel), Px.Num(), N)) { continue; }
            for (int32 i = 0; i < N; ++i)
            {
                if (Px[i] != WantLdr(R.Channel, i)) { if (Bad++ == 0) { FirstBad = i; } }
            }
        }
        TestEqual(FString::Printf(TEXT("%s: every pixel equals the serial per-pixel result (first bad %d)"),
                                  *R.Channel, FirstBad), Bad, 0);
    }
    TestEqual(TEXT("all four encoders emitted"), Seen.Num(), 4);

    // The live view's pixels, same shape.
    int32 VisBad = 0;
    if (TestTrue(TEXT("visualization: one pixel per field value"), LiveView.IsValid() && LiveView->GetLdr().Num() == N))
    {
        for (int32 i = 0; i < N; ++i) { VisBad += (LiveView->GetLdr()[i] != ColorOf(T[i])) ? 1 : 0; }
    }
    TestEqual(TEXT("visualization: every pixel equals ValueToColor in the Manual window, the partial last chunk included"),
              VisBad, 0);
    return true;
}

// ----------------------------------------------------------------------------
// (c3) A scene-capture (RGB) record: scene colour, LDR and HDR
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkSceneCaptureRecordsTest,
    "RealisticSensors.Sink.RecordsFromSceneCapture",
    TestFlags)

bool FRSSinkSceneCaptureRecordsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_rgb"));

    constexpr int32 W = 6, H = 5;
    USceneCaptureSensor* Rgb = NewObject<USceneCaptureSensor>(Fx.HostActor);
    Rgb->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Rgb->GetCommonSettings().Sinks = { Fake.Name };
    Rgb->GetCommonSettings().OutputPath = SinkTestDir() / TEXT("SceneCapture");   // absolute; never written
    Rgb->ImageWidth = W;
    Rgb->ImageHeight = H;

    // The frame's computing (what the frame worker runs) over made-up pixels, delivered as a gathered frame is (its
    // images only: a delivery also writes the frame's metadata when the switch is on).
    Rgb->GetCommonSettings().bExportFrameMetadata = false;
    // LDR: the captured colour, as a readback leaves it.
    USceneCaptureSensor::FRgbFrameInput Ldr;
    Ldr.Timing = MakeTiming(1, 1000);
    Ldr.Outputs = Rgb->Outputs;
    Ldr.Raster = FIntPoint(W, H);   // the capture-time raster: what GetFrameRaster gives a timing no capture stamped
    Ldr.bIsHDR = false;
    TArray<FColor> LdrPixels;
    LdrPixels.Init(FColor(10, 20, 30, 0), W * H);
    Ldr.Pixels = RealisticSensorsTests::MakeLdrReadbackFrame(LdrPixels, W, H);
    RealisticSensorsTests::DeliverAsCapturedFrame(*Rgb, 1, USceneCaptureSensor::ComputeFrame(MoveTemp(Ldr)));
    // HDR written as EXR: linear colour, RGBA32F.
    Rgb->Outputs.Format = EImageExportFormat::EXR;
    USceneCaptureSensor::FRgbFrameInput Hdr;
    Hdr.Timing = MakeTiming(2, 2000);
    Hdr.Outputs = Rgb->Outputs;
    Hdr.Raster = FIntPoint(W, H);
    Hdr.bIsHDR = true;
    TArray<FLinearColor> HdrPixels;
    HdrPixels.Init(FLinearColor(0.1f, 0.2f, 0.3f, 1.f), W * H);
    Hdr.Pixels = RealisticSensorsTests::MakeHdr16ReadbackFrame(HdrPixels, W, H);
    RealisticSensorsTests::DeliverAsCapturedFrame(*Rgb, 2, USceneCaptureSensor::ComputeFrame(MoveTemp(Hdr)));

    if (!TestEqual(TEXT("two records"), Fake->Records.Num(), 2))
    {
        return false;
    }
    TestTrue(TEXT("LDR RGB is Bgra8Color"), Fake->Records[0].Encoding == ESensorPixelEncoding::Bgra8Color
        && Fake->Records[0].GetKind() == ESensorRecordKind::LdrImage);
    TestTrue(TEXT("HDR EXR RGB is FloatRgba"), Fake->Records[1].Encoding == ESensorPixelEncoding::FloatRgba
        && Fake->Records[1].GetKind() == ESensorRecordKind::HdrImage);
    for (const FSensorOutputRecord& R : Fake->Records)
    {
        TestEqual(TEXT("width"), R.Width, W);
        TestEqual(TEXT("height"), R.Height, H);
    }
    return true;
}

// ----------------------------------------------------------------------------
// (c3b) A depth frame: every image the depth sensor writes is a record (RS ADR-0040 step 2)
// ----------------------------------------------------------------------------
//
// The depth sensor wrote its five kinds of image itself (FSensorExportUtils), so they reached the
// disk whatever the sink list said. Each is now an image record, and the "files" sink writes the
// file the sensor wrote: the same folder, name, extension, raster and encoder settings. The gather, the
// frame worker and the delivery run on a landed frame the test made (under -nullrhi nothing renders), in two
// passes: the fake sink alone — records, and NOTHING on disk — then fake + files.
// The pixel values are computed here by hand, not through the sensor's normaliser:
//   depth 250 and 500 cm in a 0..1000 cm linear range -> t = 0.25, 0.5
//   16-bit: floor(t * 65535) = 16383 = 0x3FFF, 32767 = 0x7FFF  -> (R, G, B) = (0x3F, 0xFF, 0), (0x7F, 0xFF, 0)
//   8-bit:  floor(t * 255) = 63, 127
//   colorized, near (200, 0, 0) to far (0, 0, 100): (150, 0, 25), (100, 0, 50)
//   RGB as EXR at exposure 2: scene colour (0.125, 0.25, 0.5) -> (0.25, 0.5, 1.0), alpha 1

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkDepthFrameRecordsTest,
    "RealisticSensors.Sink.RecordsFromDepthFrame",
    TestFlags)

bool FRSSinkDepthFrameRecordsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_depth"));

    constexpr int32 W = 6, H = 4;   // not square: a swapped width/height shows
    UTestPolledDepthSensor* Depth = NewObject<UTestPolledDepthSensor>(Fx.HostActor);
    Depth->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Depth->GetCommonSettings().Sinks = { Fake.Name };
    Depth->GetCommonSettings().bExportConfigMetadata = false;   // the frame's records only
    const FString OutDir = SinkTestDir() / TEXT("DepthFrame");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Depth->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Depth->ImageWidth = W;
    Depth->ImageHeight = H;
    Depth->FOVAngle = 75.0f;
    Fx.HostActor->AddInstanceComponent(Depth);
    Depth->RegisterComponent();

    Depth->Config.MinDepth = 0.0f;
    Depth->Config.MaxDepth = 1000.0f;
    Depth->Config.ScaleMode = EDepthScaleMode::Linear;
    Depth->Config.NearColor = FColor(200, 0, 0);
    Depth->Config.FarColor = FColor(0, 0, 100);
    Depth->RGBExposure = 2.0f;
    Depth->Outputs = {
        FDepthSensorOutputConfig(true, TEXT("raw"), EDepthSensorOutputType::DepthRawEXR),
        FDepthSensorOutputConfig(true, TEXT("raw_norm16"), EDepthSensorOutputType::DepthNormalized16),
        FDepthSensorOutputConfig(true, TEXT("raw_norm8"), EDepthSensorOutputType::DepthNormalized8),
        FDepthSensorOutputConfig(true, TEXT("raw_colorized"), EDepthSensorOutputType::DepthColorized),
        FDepthSensorOutputConfig(true, TEXT("rgb"), EDepthSensorOutputType::RGB),
        FDepthSensorOutputConfig(true, TEXT("rgb_jpg"), EDepthSensorOutputType::RGB, EImageExportFormat::JPG, 77),
        FDepthSensorOutputConfig(true, TEXT("rgb_exr"), EDepthSensorOutputType::RGB, EImageExportFormat::EXR),
        FDepthSensorOutputConfig(false, TEXT("off"), EDepthSensorOutputType::DepthRawEXR),   // disabled: no record
    };
    const FWantImage Want[] = {
        { TEXT("raw"),           TEXT("exr"), ESensorRecordKind::HdrImage, ESensorPixelEncoding::FloatDepthCm,    EImageExportFormat::EXR, 90 },
        { TEXT("raw_norm16"),    TEXT("png"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Norm16RG,        EImageExportFormat::PNG, 0 },
        { TEXT("raw_norm8"),     TEXT("png"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Gray8,           EImageExportFormat::PNG, 0 },
        { TEXT("raw_colorized"), TEXT("png"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8FalseColor, EImageExportFormat::PNG, 0 },
        { TEXT("rgb"),           TEXT("png"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8Color,      EImageExportFormat::PNG, 90 },
        { TEXT("rgb_jpg"),       TEXT("jpg"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8Color,      EImageExportFormat::JPG, 77 },
        { TEXT("rgb_exr"),       TEXT("exr"), ESensorRecordKind::HdrImage, ESensorPixelEncoding::FloatRgba,       EImageExportFormat::EXR, 90 },
    };

    Depth->InitializeSensor();
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Depth->IsInitialized() && Depth->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }

    // As a readback lands: scene colour in RGB, depth (cm) in alpha. Pixel 0 is at 250 cm, every
    // other pixel at 500 cm.
    auto Export = [Depth, W, H](const FSensorTimingInfo& Timing)
    {
        Depth->Landed.Frame = Timing.FrameNumber;
        Depth->Landed.Timing = Timing;
        Depth->Landed.Pixels.Init(FLinearColor(0.125f, 0.25f, 0.5f, 500.0f), W * H);
        Depth->Landed.Pixels[0].A = 250.0f;
        FReadbackFrame Frame;
        Frame.Frame = Timing.FrameNumber;
        Frame.TimingInfo = Timing;
        return RealisticSensorsTests::ExportThroughFrameWorker(*Depth, Frame);
    };
    auto Stamped = [Depth](int64 Frame, int64 EndNs)
    {
        FSensorTimingInfo Timing = MakeTiming(Frame, EndNs);
        Timing.CameraIntrinsics = Depth->DescribeCamera();   // as PerformCapture stamps a frame
        return Timing;
    };

    // Pass 1: the fake alone. Every image is a record; nothing is written.
    {
        const FSensorTimingInfo Timing = Stamped(7, 7000000123);
        TestTrue(TEXT("[fake] the frame was gathered"), Export(Timing));
        const TArray<FString> Manifest = ManifestOf(Fake->Records, *Depth);

        CheckImageRecords(*this, TEXT("fake"), *Depth, Fx.HostActor, ImagesOf(Fake->Records), Want, Timing, W, H, /*bExpectCamera*/ true);
        TestEqual(TEXT("[fake] no file sink listed: the file manifest is empty"), Manifest.Num(), 0);
        TestTrue(TEXT("[fake] the export queue is idle"), FSensorExportUtils::FlushPendingExports(10.0f));
        const TArray<FString> OnDisk = FilesUnder(OutDir);
        TestEqual(FString::Printf(TEXT("[fake] a list without \"files\" writes NO depth file (found: %s)"),
            *FString::Join(OnDisk, TEXT(", "))), OnDisk.Num(), 0);

        // The pixels, by hand (see the header of this test).
        if (const FSensorOutputRecord* R = FindChannel(Fake->Records, TEXT("raw")); R && R->GetKind() == ESensorRecordKind::HdrImage)
        {
            const TArray<FLinearColor>& Px = R->Payload->GetHdr();
            TestTrue(TEXT("[fake] raw: depth in cm in R, copied to G and B, alpha 1"),
                Px[0] == FLinearColor(250.0f, 250.0f, 250.0f, 1.0f) && Px[1] == FLinearColor(500.0f, 500.0f, 500.0f, 1.0f));
        }
        if (const FSensorOutputRecord* R = FindChannel(Fake->Records, TEXT("raw_norm16")); R && R->GetKind() == ESensorRecordKind::LdrImage)
        {
            const TArray<FColor>& Px = R->Payload->GetLdr();
            TestTrue(FString::Printf(TEXT("[fake] raw_norm16: R = high byte, G = low byte, B = 0 (got %d %d %d, %d %d %d)"),
                    Px[0].R, Px[0].G, Px[0].B, Px[1].R, Px[1].G, Px[1].B),
                Px[0] == FColor(0x3F, 0xFF, 0, 255) && Px[1] == FColor(0x7F, 0xFF, 0, 255));
        }
        if (const FSensorOutputRecord* R = FindChannel(Fake->Records, TEXT("raw_norm8")); R && R->GetKind() == ESensorRecordKind::LdrImage)
        {
            const TArray<FColor>& Px = R->Payload->GetLdr();
            TestTrue(FString::Printf(TEXT("[fake] raw_norm8: one value in R = G = B (got %d, %d)"), Px[0].R, Px[1].R),
                Px[0] == FColor(63, 63, 63, 255) && Px[1] == FColor(127, 127, 127, 255));
        }
        if (const FSensorOutputRecord* R = FindChannel(Fake->Records, TEXT("raw_colorized")); R && R->GetKind() == ESensorRecordKind::LdrImage)
        {
            const TArray<FColor>& Px = R->Payload->GetLdr();
            TestTrue(FString::Printf(TEXT("[fake] raw_colorized: near-to-far ramp (got %d %d %d, %d %d %d)"),
                    Px[0].R, Px[0].G, Px[0].B, Px[1].R, Px[1].G, Px[1].B),
                Px[0] == FColor(150, 0, 25, 255) && Px[1] == FColor(100, 0, 50, 255));
        }
        if (const FSensorOutputRecord* R = FindChannel(Fake->Records, TEXT("rgb_exr")); R && R->GetKind() == ESensorRecordKind::HdrImage)
        {
            const TArray<FLinearColor>& Px = R->Payload->GetHdr();
            TestTrue(TEXT("[fake] rgb_exr: scene colour times the exposure, alpha 1 (not the depth)"),
                Px[0] == FLinearColor(0.25f, 0.5f, 1.0f, 1.0f) && Px[1] == FLinearColor(0.25f, 0.5f, 1.0f, 1.0f));
        }
    }

    // Pass 2: fake + files. The manifest is what the file sink took, in output order, and on disk.
    {
        Fake->Records.Reset();
        Depth->GetCommonSettings().Sinks = { Fake.Name, FName(RS::FileSinkName) };
        const FSensorTimingInfo Timing = Stamped(8, 8000000456);
        TestTrue(TEXT("[fake+files] the frame was gathered"), Export(Timing));

        CheckImageRecords(*this, TEXT("fake+files"), *Depth, Fx.HostActor, ImagesOf(Fake->Records), Want, Timing, W, H, /*bExpectCamera*/ true);
        TArray<FString> WantFiles;
        for (const FWantImage& Wn : Want)
        {
            WantFiles.Add(FString::Printf(TEXT("%s/000008.%s"), Wn.Channel, Wn.Extension));
        }
        const TArray<FString> Relative = ManifestOf(Fake->Records, *Depth);
        TestTrue(FString::Printf(TEXT("[fake+files] the manifest lists the seven files, in output order (got: %s)"),
            *FString::Join(Relative, TEXT(", "))), Relative == WantFiles);
        TestTrue(TEXT("[fake+files] the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        for (const FString& Rel : WantFiles)
        {
            TestTrue(FString::Printf(TEXT("[fake+files] %s is on disk"), *Rel), IFileManager::Get().FileSize(*(OutDir / Rel)) > 0);
        }
        TestEqual(TEXT("[fake+files] and nothing else is but the frame's metadata"), FilesUnder(OutDir).Num(), WantFiles.Num() + 1);
    }

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (c3c) An optical-flow frame: the raw EXR and the colorized image are records
// ----------------------------------------------------------------------------
//
// As the depth test. The raw flow has a tag of its own: two floats a pixel, R = dx and G = dy in
// pixels, +x right, +y down — never "one float in R" (FloatScalar), which would drop dy in a sink
// that re-encodes by tag. The Middlebury .flo file is not an image: it is a DATA record (RS
// ADR-0040 step 4), kind Binary, tagged FlowMiddleburyFlo, holding the bytes the sensor wrote
// itself before — so with a list that lacks "files" no flow file is on disk at all.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkFlowFrameRecordsTest,
    "RealisticSensors.Sink.RecordsFromFlowFrame",
    TestFlags)

bool FRSSinkFlowFrameRecordsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_flow"));

    constexpr int32 W = 6, H = 4;
    UTestPolledFlowSensor* Flow = NewObject<UTestPolledFlowSensor>(Fx.HostActor);
    Flow->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Flow->GetCommonSettings().Sinks = { Fake.Name };
    Flow->GetCommonSettings().bExportConfigMetadata = false;   // the frame's records only
    const FString OutDir = SinkTestDir() / TEXT("FlowFrame");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Flow->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Flow->ImageWidth = W;
    Flow->ImageHeight = H;
    Flow->FOVAngle = 80.0f;
    Fx.HostActor->AddInstanceComponent(Flow);
    Flow->RegisterComponent();

    FOpticalFlowOutputConfig Colorized(true, TEXT("raw_colorized"), EOpticalFlowOutputType::FlowColorized);
    Colorized.ImageFormat = EImageExportFormat::JPG;
    Colorized.Quality = 61;
    Flow->Outputs = {
        FOpticalFlowOutputConfig(true, TEXT("raw"), EOpticalFlowOutputType::FlowRawEXR),
        Colorized,
        FOpticalFlowOutputConfig(false, TEXT("off"), EOpticalFlowOutputType::FlowRawEXR),   // disabled: no record
    };
    const FWantImage Want[] = {
        { TEXT("raw"),           TEXT("exr"), ESensorRecordKind::HdrImage, ESensorPixelEncoding::FloatFlowPx,     EImageExportFormat::EXR, 90 },
        { TEXT("raw_colorized"), TEXT("jpg"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8FalseColor, EImageExportFormat::JPG, 61 },
    };

    Flow->Config.MaxFlow = 0.5f;
    static_cast<UCameraSensorBase*>(Flow)->InitializeSensor();   // public on the base
    if (!TestTrue(TEXT("precondition: initialized, with a frame worker"), Flow->IsInitialized() && Flow->GetFramePipelineForTest().GetFrameWorkerForTest())) { return false; }

    // Pixel 0 moved 3 px right and 1.5 px down, pixel 1 moved 1.5 px left; the rest are at rest.
    TArray<float> FlowX, FlowY;
    FlowX.Init(0.0f, W * H);
    FlowY.Init(0.0f, W * H);
    FlowX[0] = 3.0f;
    FlowY[0] = 1.5f;
    FlowX[1] = -1.5f;
    // As a readback lands: the material's encoding of that flow at a MaxFlow of half the image, by hand:
    // R = 0.5 + dx / 6 px, G = 0.5 - dy / 4 px.
    auto Export = [Flow, W, H](const FSensorTimingInfo& Timing)
    {
        Flow->Landed.Frame = Timing.FrameNumber;
        Flow->Landed.Timing = Timing;
        Flow->Landed.Pixels.Init(FLinearColor(0.5f, 0.5f, 0.0f, 1.0f), W * H);
        Flow->Landed.Pixels[0] = FLinearColor(1.0f, 0.125f, 0.0f, 1.0f);
        Flow->Landed.Pixels[1] = FLinearColor(0.25f, 0.5f, 0.0f, 1.0f);
        FReadbackFrame Frame;
        Frame.Frame = Timing.FrameNumber;
        Frame.TimingInfo = Timing;
        return RealisticSensorsTests::ExportThroughFrameWorker(*Flow, Frame);
    };
    auto Stamped = [Flow](int64 Frame, int64 EndNs)
    {
        FSensorTimingInfo Timing = MakeTiming(Frame, EndNs);
        Timing.CameraIntrinsics = Flow->DescribeCamera();   // as PerformCapture stamps a frame
        return Timing;
    };

    // Pass 1: the fake alone, and no .flo output. Both images are records; nothing is written.
    {
        const FSensorTimingInfo Timing = Stamped(7, 7000000123);
        TestTrue(TEXT("[fake] the frame was gathered"), Export(Timing));
        const TArray<FString> Manifest = ManifestOf(Fake->Records, *Flow);

        CheckImageRecords(*this, TEXT("fake"), *Flow, Fx.HostActor, ImagesOf(Fake->Records), Want, Timing, W, H, /*bExpectCamera*/ true);
        TestEqual(TEXT("[fake] no file sink listed: the file manifest is empty"), Manifest.Num(), 0);
        TestTrue(TEXT("[fake] the export queue is idle"), FSensorExportUtils::FlushPendingExports(10.0f));
        const TArray<FString> OnDisk = FilesUnder(OutDir);
        TestEqual(FString::Printf(TEXT("[fake] a list without \"files\" writes NO flow image (found: %s)"),
            *FString::Join(OnDisk, TEXT(", "))), OnDisk.Num(), 0);

        if (const FSensorOutputRecord* R = FindChannel(Fake->Records, TEXT("raw")); R && R->GetKind() == ESensorRecordKind::HdrImage)
        {
            const TArray<FLinearColor>& Px = R->Payload->GetHdr();
            TestTrue(TEXT("[fake] raw: R = dx, G = dy in pixels, B = 0, alpha 1"),
                Px[0] == FLinearColor(3.0f, 1.5f, 0.0f, 1.0f) && Px[1] == FLinearColor(-1.5f, 0.0f, 0.0f, 1.0f)
                && Px[2] == FLinearColor(0.0f, 0.0f, 0.0f, 1.0f));
        }
        if (const FSensorOutputRecord* R = FindChannel(Fake->Records, TEXT("raw_colorized")); R && R->GetKind() == ESensorRecordKind::LdrImage)
        {
            const TArray<FColor>& Px = R->Payload->GetLdr();
            // The colour wheel: a pixel at rest is white (saturation 0, value 1); a moving one is not.
            TestTrue(TEXT("[fake] raw_colorized: rest is white, motion is a colour"),
                Px[2] == FColor(255, 255, 255, 255) && Px[0] != FColor(255, 255, 255, 255) && Px[0].A == 255);
        }
    }

    // Pass 2: the fake alone still, with the .flo output on. The .flo is a data record too (RS
    // ADR-0040 step 4): tagged as Middlebury flow, holding the encoder's bytes — and not on disk.
    {
        Fake->Records.Reset();
        Flow->Outputs.Add(FOpticalFlowOutputConfig(true, TEXT("flo"), EOpticalFlowOutputType::FlowFLO));
        const FSensorTimingInfo Timing = Stamped(8, 8000000000);
        TestTrue(TEXT("[fake, .flo on] the frame was gathered"), Export(Timing));
        const TArray<FString> Manifest = ManifestOf(Fake->Records, *Flow);

        TestEqual(TEXT("[fake, .flo on] no file sink listed: the file manifest is empty"), Manifest.Num(), 0);
        if (TestEqual(TEXT("[fake, .flo on] four records: the two images, the .flo and the metadata"), Fake->Records.Num(), 4))
        {
            const FSensorOutputRecord& R = Fake->Records[2];
            const FWantData WantFlo = { TEXT("flo"), TEXT("flo"), ESensorRecordKind::Binary, ESensorDataEncoding::FlowMiddleburyFlo, false };
            CheckDataRecord(*this, TEXT("fake, .flo on"), *Flow, Fx.HostActor, R, WantFlo, Timing);
            if (R.GetKind() == ESensorRecordKind::Binary)
            {
                const TArray<uint8>& Bytes = R.Payload->GetBinary();
                TestTrue(TEXT("[fake, .flo on] the bytes are the encoder's"),
                    Bytes == UOpticalFlowSensor::EncodeFlo(FlowX, FlowY, W, H));
                // By hand: "PIEH", width 6, height 4, then pixel 0 = (3.0, 1.5), little-endian.
                const uint8 Head[] = { 'P', 'I', 'E', 'H', 6, 0, 0, 0, 4, 0, 0, 0, 0x00, 0x00, 0x40, 0x40, 0x00, 0x00, 0xC0, 0x3F };
                TestTrue(FString::Printf(TEXT("[fake, .flo on] header and first pair, by hand (%d bytes)"), Bytes.Num()),
                    Bytes.Num() == 12 + W * H * 8 && FMemory::Memcmp(Bytes.GetData(), Head, sizeof(Head)) == 0);
                TestFalse(TEXT("[fake, .flo on] encoded where it always was: not a deferred payload"), R.Payload->IsDeferred());
            }
        }
        TestTrue(TEXT("[fake, .flo on] the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        const TArray<FString> OnDisk = FilesUnder(OutDir);
        TestEqual(FString::Printf(TEXT("[fake, .flo on] a list without \"files\" writes NO .flo (found: %s)"),
            *FString::Join(OnDisk, TEXT(", "))), OnDisk.Num(), 0);
    }

    // Pass 3: fake + files. The manifest is the three files, in output order, and they are on disk.
    {
        Fake->Records.Reset();
        IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
        Flow->GetCommonSettings().Sinks = { Fake.Name, FName(RS::FileSinkName) };
        const FSensorTimingInfo Timing = Stamped(10, 10000000456);
        TestTrue(TEXT("[fake+files] the frame was gathered"), Export(Timing));

        CheckImageRecords(*this, TEXT("fake+files"), *Flow, Fx.HostActor, ImagesOf(Fake->Records), Want, Timing, W, H, /*bExpectCamera*/ true);
        const TArray<FString> WantFiles = { TEXT("raw/000010.exr"), TEXT("raw_colorized/000010.jpg"), TEXT("flo/000010.flo") };
        const TArray<FString> Relative = ManifestOf(Fake->Records, *Flow);
        TestTrue(FString::Printf(TEXT("[fake+files] the manifest lists the three files, in output order (got: %s)"),
            *FString::Join(Relative, TEXT(", "))), Relative == WantFiles);
        TestTrue(TEXT("[fake+files] the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        for (const FString& Rel : WantFiles)
        {
            TestTrue(FString::Printf(TEXT("[fake+files] %s is on disk"), *Rel), IFileManager::Get().FileSize(*(OutDir / Rel)) > 0);
        }
        TestEqual(TEXT("[fake+files] and nothing else is but the frame's metadata"), FilesUnder(OutDir).Num(), WantFiles.Num() + 1);
    }

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (c3f) A LiDAR frame: each point file is a data record (RS ADR-0040 step 4)
// ----------------------------------------------------------------------------
//
// The LiDAR wrote its point files itself. Each is now ONE record per frame — Binary or Text, as
// its bytes are — tagged with what the bytes are, emitted through the function the camera
// sensors' data files use too (FSensorOutput::EmitFrameData; the LiDAR is a USensorBase). Each
// frame is a synchronous capture handed over with seeded points, computed and delivered by the
// sensor's own pipeline, and the bytes are written out here by hand from the formats' definitions:
//   point 0: (100, 200, -50) cm, normal (0, -1, 0), intensity 0.5, incidence 0.25, class 7,
//            instance 3, channel 5, colour (10, 20, 30, 255)
//   point 1: (-300, -400, 25) cm, normal (0.6, -0.8, 0), intensity 0.25, incidence 0.125, class 9,
//            instance 258, channel 2, colour (1, 2, 3, 4)
//   KITTI: metres, y negated -> (1, -2, -0.5, 0.5), (-3, 4, 0.25, 0.25) as float32
//   label: class | instance << 16 -> 0x00030007, 0x01020009 as uint32
// A frame with NO point still emits its .bin and .label — empty — and the file sink still writes
// them as empty files: the frame's metadata lists them.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkLiDARFrameRecordsTest,
    "RealisticSensors.Sink.RecordsFromLiDARFrame",
    TestFlags)

bool FRSSinkLiDARFrameRecordsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_lidar"));

    UTestLiDARSensor* Lidar = NewObject<UTestLiDARSensor>(Fx.HostActor);
    Lidar->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Lidar->GetCommonSettings().bExportConfigMetadata = false;   // the frames' records alone
    const FString OutDir = SinkTestDir() / TEXT("LiDARFrame");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Lidar->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Lidar->Outputs = {
        FLiDAROutputConfig(true, TEXT("points_bin"), ELiDAROutputType::PointCloudBin),
        FLiDAROutputConfig(true, TEXT("raw"), ELiDAROutputType::PointCloudCSV),
        FLiDAROutputConfig(true, TEXT("raw_labeled"), ELiDAROutputType::SemanticLabels),
        FLiDAROutputConfig(false, TEXT("off"), ELiDAROutputType::PointCloudBin),   // disabled: no record
    };
    Fx.HostActor->AddInstanceComponent(Lidar);
    Lidar->RegisterComponent();

    const FWantData Want[] = {
        { TEXT("points_bin"),  TEXT("bin"),   ESensorRecordKind::Binary, ESensorDataEncoding::LidarPointsKittiBin,      true },
        { TEXT("raw"),         TEXT("csv"),   ESensorRecordKind::Text,   ESensorDataEncoding::LidarPointsCsv,           false },
        { TEXT("raw_labeled"), TEXT("label"), ESensorRecordKind::Binary, ESensorDataEncoding::LidarLabelsSemanticKitti, true },
    };
    const float KittiFloats[] = { 1.0f, -2.0f, -0.5f, 0.5f, -3.0f, 4.0f, 0.25f, 0.25f };
    const uint32 Labels[] = { 0x00030007u, 0x01020009u };
    const FString Csv = TEXT("x,y,z,nx,ny,nz,intensity,incidence_angle,class_id,instance_id,channel_id,r,g,b,a\n")
        TEXT("1.000000,-2.000000,-0.500000,0.0000,1.0000,0.0000,0.5000,0.2500,7,3,5,10,20,30,255\n")
        TEXT("-3.000000,4.000000,0.250000,0.6000,0.8000,0.0000,0.2500,0.1250,9,258,2,1,2,3,4\n");
    const FString CsvHeaderOnly = TEXT("x,y,z,nx,ny,nz,intensity,incidence_angle,class_id,instance_id,channel_id,r,g,b,a\n");

    auto SeedTwoPoints = [Lidar]()
    {
        FLiDARPoint A;
        A.Position = FVector(100.0, 200.0, -50.0); A.Normal = FVector(0.0, -1.0, 0.0); A.Intensity = 0.5f; A.Range = 229.0f;
        A.IncidenceAngle = 0.25f; A.ClassID = 7; A.ChannelID = 5; A.InstanceID = 3; A.Color = FColor(10, 20, 30, 255);
        FLiDARPoint B;
        B.Position = FVector(-300.0, -400.0, 25.0); B.Normal = FVector(0.6, -0.8, 0.0); B.Intensity = 0.25f; B.Range = 500.6f;
        B.IncidenceAngle = 0.125f; B.ClassID = 9; B.ChannelID = 2; B.InstanceID = 258; B.Color = FColor(1, 2, 3, 4);
        Lidar->SeedPoints = TArray<FLiDARPoint>{ A, B };
    };
    // One frame, delivered before this returns; its metadata's output_files. Each is its session's first capture, so
    // the empty scan behind the seeded points is not named in a Warning.
    ISensorInterface* Sensor = Lidar;   // the lifecycle is protected in the sensor
    Sensor->InitializeSensor();
    auto Capture = [this, Lidar, Sensor, &Fake](FSensorTimingInfo Timing)
    {
        Sensor->OnRecordingSessionStarted();
        Timing.IntervalNs = 0;
        Timing.bSynchronous = true;
        TestTrue(TEXT("the capture is made"), Lidar->PerformCapture(Timing));
        TArray<FString> Manifest;
        const FSensorOutputRecord* Metadata = FindChannel(Fake->Records, *Lidar->GetCommonSettings().MetadataSubfolder);
        TSharedPtr<FJsonObject> Root;
        if (TestTrue(TEXT("the frame's metadata came last, and parses"), Metadata && Metadata == &Fake->Records.Last()
                && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Metadata->Payload->GetText()), Root) && Root.IsValid()))
        {
            Root->TryGetStringArrayField(TEXT("output_files"), Manifest);
        }
        return Manifest;
    };
    auto BytesOf = [](const void* Data, int32 Size) { return TArray<uint8>(static_cast<const uint8*>(Data), Size); };
    auto CheckFrame = [&](const TCHAR* Pass, const FSensorTimingInfo& Timing, const TArray<uint8>& WantBin,
                          const FString& WantCsv, const TArray<uint8>& WantLabel)
    {
        if (!TestEqual(FString::Printf(TEXT("[%s] one data record per enabled output, and the metadata"), Pass), Fake->Records.Num(), 4))
        {
            return;
        }
        for (int32 i = 0; i < 3; ++i)
        {
            CheckDataRecord(*this, Pass, *Lidar, Fx.HostActor, Fake->Records[i], Want[i], Timing);
            TestFalse(FString::Printf(TEXT("[%s] %s: encoded where it always was (not deferred)"), Pass, Want[i].Channel),
                Fake->Records[i].Payload->IsDeferred());
        }
        if (Fake->Records[0].GetKind() == ESensorRecordKind::Binary)
        {
            TestTrue(FString::Printf(TEXT("[%s] points_bin: x, y, z in metres (y negated), intensity, as float32 (%lld bytes)"),
                Pass, Fake->Records[0].Payload->Num()), Fake->Records[0].Payload->GetBinary() == WantBin);
        }
        if (Fake->Records[1].GetKind() == ESensorRecordKind::Text)
        {
            TestEqual(FString::Printf(TEXT("[%s] raw: the CSV text"), Pass), Fake->Records[1].Payload->GetText(), WantCsv);
        }
        if (Fake->Records[2].GetKind() == ESensorRecordKind::Binary)
        {
            TestTrue(FString::Printf(TEXT("[%s] raw_labeled: class | instance << 16 as uint32 (%lld bytes)"),
                Pass, Fake->Records[2].Payload->Num()), Fake->Records[2].Payload->GetBinary() == WantLabel);
        }
    };
    auto OnDiskBytes = [&OutDir](const TCHAR* Rel, TArray<uint8>& Out)
    {
        return FFileHelper::LoadFileToArray(Out, *(OutDir / Rel));
    };

    // Pass 1: the fake alone. Three tagged records; nothing is written.
    {
        Lidar->GetCommonSettings().Sinks = { Fake.Name };
        SeedTwoPoints();
        const FSensorTimingInfo Timing = MakeTiming(7, 7000000123);
        const TArray<FString> Manifest = Capture(Timing);

        CheckFrame(TEXT("fake"), Timing, BytesOf(KittiFloats, sizeof(KittiFloats)), Csv, BytesOf(Labels, sizeof(Labels)));
        TestEqual(TEXT("[fake] no file sink listed: the file manifest is empty"), Manifest.Num(), 0);
        TestTrue(TEXT("[fake] the export queue is idle"), FSensorExportUtils::FlushPendingExports(10.0f));
        const TArray<FString> OnDisk = FilesUnder(OutDir);
        TestEqual(FString::Printf(TEXT("[fake] a list without \"files\" writes NO point file (found: %s)"),
            *FString::Join(OnDisk, TEXT(", "))), OnDisk.Num(), 0);
    }

    // Pass 2: fake + files. The manifest is the three files, in output order; their bytes on
    // disk are the records'.
    {
        Fake->Records.Reset();
        Lidar->GetCommonSettings().Sinks = { Fake.Name, FName(RS::FileSinkName) };
        SeedTwoPoints();
        const FSensorTimingInfo Timing = MakeTiming(8, 8000000456);
        const TArray<FString> Manifest = Capture(Timing);

        CheckFrame(TEXT("fake+files"), Timing, BytesOf(KittiFloats, sizeof(KittiFloats)), Csv, BytesOf(Labels, sizeof(Labels)));
        TArray<FString> Relative;
        for (const FString& Entry : Manifest)
        {
            FString Rel = Entry;
            Rel.RemoveFromStart(Lidar->GetExportBasePath() + TEXT("/"));
            Relative.Add(Rel);
        }
        TestTrue(FString::Printf(TEXT("[fake+files] the manifest lists the three files, in output order (got: %s)"),
            *FString::Join(Relative, TEXT(", "))),
            Relative == TArray<FString>{ TEXT("points_bin/000008.bin"), TEXT("raw/000008.csv"), TEXT("raw_labeled/000008.label") });
        TestTrue(TEXT("[fake+files] the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        TArray<uint8> Bin, Label;
        FString Text;
        TestTrue(TEXT("[fake+files] the .bin on disk is the KITTI bytes"),
            OnDiskBytes(TEXT("points_bin/000008.bin"), Bin) && Bin == BytesOf(KittiFloats, sizeof(KittiFloats)));
        TestTrue(TEXT("[fake+files] the .label on disk is the label bytes"),
            OnDiskBytes(TEXT("raw_labeled/000008.label"), Label) && Label == BytesOf(Labels, sizeof(Labels)));
        TestTrue(TEXT("[fake+files] the CSV on disk is the CSV text"),
            FFileHelper::LoadFileToString(Text, *(OutDir / TEXT("raw/000008.csv"))) && Text == Csv);
    }

    // Pass 3: a frame with no point. The .bin and the .label are empty records that say an empty
    // payload is data, and the file sink writes them as empty FILES; the CSV is its header.
    {
        Fake->Records.Reset();
        Lidar->SeedPoints = TArray<FLiDARPoint>();
        const FSensorTimingInfo Timing = MakeTiming(9, 9000000789);
        const TArray<FString> Manifest = Capture(Timing);

        CheckFrame(TEXT("no points"), Timing, TArray<uint8>(), CsvHeaderOnly, TArray<uint8>());
        TestEqual(TEXT("[no points] the manifest still lists the three files"), Manifest.Num(), 3);
        TestTrue(TEXT("[no points] the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        for (const TCHAR* Rel : { TEXT("points_bin/000009.bin"), TEXT("raw_labeled/000009.label") })
        {
            TestEqual(FString::Printf(TEXT("[no points] %s is on disk, and empty"), Rel),
                IFileManager::Get().FileSize(*(OutDir / Rel)), static_cast<int64>(0));
        }
    }

    Sensor->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (c3g) A deferred payload is produced once, by its first reader, on that reader's thread
// ----------------------------------------------------------------------------
//
// The DVS encodes an event file from a batch of events — too heavy for the game thread, which is
// where a record is emitted. Its payload is deferred: the emitter hands over a function, and the
// bytes exist from the first read on. With the file sink the only reader, that read is its queued
// write: the encode runs on the export pool, as it did when the sensor queued the job itself.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkDeferredPayloadTest,
    "RealisticSensors.Sink.DeferredPayloadIsProducedOnceByItsFirstReader",
    TestFlags)

bool FRSSinkDeferredPayloadTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_deferred"));
    const FString OutDir = SinkTestDir() / TEXT("Deferred");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Manual);
    Sensor->GetCommonSettings().OutputPath = OutDir;
    Sensor->GetCommonSettings().Sinks = { Fake.Name, FName(RS::FileSinkName) };   // the fake stores the record and reads nothing

    struct FProduced
    {
        std::atomic<int32> Calls{0};
        std::atomic<uint32> ThreadId{0};
    };
    const uint32 GameThread = FPlatformTLS::GetCurrentThreadId();
    const TArray<uint8> Bytes = { 1, 2, 3, 4, 5 };

    // 1. Binary, read first by the file sink's queued write.
    {
        const TSharedRef<FProduced, ESPMode::ThreadSafe> Seen = MakeShared<FProduced, ESPMode::ThreadSafe>();
        const FSensorPayloadRef Payload = FSensorPayload::MakeDeferredBinary([Seen, Bytes]()
        {
            ++Seen->Calls;
            Seen->ThreadId = FPlatformTLS::GetCurrentThreadId();
            return Bytes;
        });
        TestTrue(TEXT("a deferred binary payload: Binary, deferred"), Payload->GetKind() == ESensorRecordKind::Binary && Payload->IsDeferred());
        TestFalse(TEXT("an ordinary payload is not deferred"), FSensorPayload::MakeBinary(TArray<uint8>(Bytes))->IsDeferred());

        const FString File = FSensorOutput::EmitFrameData(*Sensor, MakeTiming(1, 1000), TEXT("events"), TEXT("dvs"),
            Payload, ESensorDataEncoding::DvsEventsDvs2);
        TestEqual(TEXT("the file sink took the record"), File, FString(TEXT("events/000001.dvs")));
        TestTrue(TEXT("the write drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        TestEqual(TEXT("produced once"), Seen->Calls.load(), 1);
        TestTrue(TEXT("...on the export thread, not on the game thread that emitted the record"),
            Seen->ThreadId.load() != 0 && Seen->ThreadId.load() != GameThread);
        TestTrue(TEXT("a later reader on the game thread gets the same bytes"), Payload->GetBinary() == Bytes && Payload->Num() == 5);
        TestEqual(TEXT("...without producing them again"), Seen->Calls.load(), 1);
        TArray<uint8> OnDisk;
        TestTrue(TEXT("the file holds them"), FFileHelper::LoadFileToArray(OnDisk, *(OutDir / File)) && OnDisk == Bytes);
    }

    // 2. Text, read first on the game thread (a sink that reads in Consume): produced there, once;
    //    the file sink's write then reuses it.
    {
        const TSharedRef<FProduced, ESPMode::ThreadSafe> Seen = MakeShared<FProduced, ESPMode::ThreadSafe>();
        const FSensorPayloadRef Payload = FSensorPayload::MakeDeferredText([Seen]()
        {
            ++Seen->Calls;
            Seen->ThreadId = FPlatformTLS::GetCurrentThreadId();
            return FString(TEXT("x,y,t,p\n1,2,3,1\n"));
        });
        TestTrue(TEXT("a deferred text payload: Text, deferred"), Payload->GetKind() == ESensorRecordKind::Text && Payload->IsDeferred());
        TestEqual(TEXT("the first read produces the text"), Payload->GetText(), FString(TEXT("x,y,t,p\n1,2,3,1\n")));
        TestTrue(TEXT("...on the reader's thread"), Seen->Calls.load() == 1 && Seen->ThreadId.load() == GameThread);

        const FString File = FSensorOutput::EmitFrameData(*Sensor, MakeTiming(2, 2000), TEXT("events_csv"), TEXT("csv"),
            Payload, ESensorDataEncoding::DvsEventsCsv);
        TestTrue(TEXT("the write drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        TestEqual(TEXT("the file sink's write did not produce it again"), Seen->Calls.load(), 1);
        FString OnDisk;
        TestTrue(TEXT("the file holds the text"), FFileHelper::LoadFileToString(OnDisk, *(OutDir / File))
            && OnDisk == TEXT("x,y,t,p\n1,2,3,1\n"));
    }

    // 3. A producer that yields nothing: the record is accepted (queued), the write job finds
    //    the empty result and writes no file — a failed export, said once.
    {
        AddExpectedMessagePlain(TEXT("Failed to export"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        const FString File = FSensorOutput::EmitFrameData(*Sensor, MakeTiming(3, 3000), TEXT("events"), TEXT("dvs"),
            FSensorPayload::MakeDeferredBinary([]() { return TArray<uint8>(); }), ESensorDataEncoding::DvsEventsDvs2);
        TestFalse(TEXT("an empty deferred payload is queued (it is not known to be empty yet)"), File.IsEmpty());
        TestTrue(TEXT("the write drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        TestFalse(TEXT("...and no file is written for it"), IFileManager::Get().FileExists(*(OutDir / TEXT("events/000003.dvs"))));
    }

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (r1) A table's rows as text
// ----------------------------------------------------------------------------
//
// imu_data.csv and dvs_diagnostic.csv were written with printf formats: "%lld" for integers,
// "%.6f" / "%.8f" for floats. A Rows record carries VALUES; the column says how a float is
// spelled, and FSensorRows::RowLine is the one place that spells a row — the file sink writes
// what it returns. The expected strings are written out here.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkRowsAsCsvTextTest,
    "RealisticSensors.Sink.RowsAsCsvText",
    TestFlags)

bool FRSSinkRowsAsCsvTextTest::RunTest(const FString& Parameters)
{
    FSensorRows Rows;
    Rows.Columns = {
        FSensorRowColumn::Integer(TEXT("t_ns")),
        FSensorRowColumn::Float(TEXT("six"), 6),
        FSensorRowColumn::Float(TEXT("eight"), 8),
        FSensorRowColumn::Integer(TEXT("flag")),
    };
    TestEqual(TEXT("no rows yet"), Rows.NumRows(), 0);
    TestEqual(TEXT("the header: the column names, comma-separated, no newline"), Rows.HeaderLine(), FString(TEXT("t_ns,six,eight,flag")));

    // An integer past 2^53 (a nanosecond stamp must not go through a double), a float that
    // rounds in its last kept digit, negative values, and zero.
    Rows.AddRow({ 9007199254740993LL, 9.80665, 0.123456789, 1 });
    Rows.AddRow({ -5LL, -0.25, -1234.5, 0 });
    Rows.AddRow({ 0LL, 0.0, 0.0, 0 });
    TestEqual(TEXT("three rows"), Rows.NumRows(), 3);
    TestEqual(TEXT("row 0"), Rows.RowLine(0), FString(TEXT("9007199254740993,9.806650,0.12345679,1")));
    TestEqual(TEXT("row 1"), Rows.RowLine(1), FString(TEXT("-5,-0.250000,-1234.50000000,0")));
    TestEqual(TEXT("row 2"), Rows.RowLine(2), FString(TEXT("0,0.000000,0.00000000,0")));

    // The same call the sensors' own code made, for values of the kind they write.
    const double Accel = -9.8066501617431641;
    const float Threshold = 0.2f;
    FSensorRows Like;
    Like.Columns = { FSensorRowColumn::Float(TEXT("a"), 6), FSensorRowColumn::Float(TEXT("b"), 6) };
    Like.AddRow({ Accel, Threshold });
    TestEqual(TEXT("a row is what \"%.6f,%.6f\" printed for the same values"), Like.RowLine(0),
        FString::Printf(TEXT("%.6f,%.6f"), Accel, Threshold));

    // A value of another type than its column's is REFUSED, not printed as 0: the row is not
    // added, and an Error names the column. (RowLine reads the member the column names.)
    AddExpectedErrorPlain(TEXT("FSensorRows::AddRow"), EAutomationExpectedErrorFlags::Contains, 3);
    TestFalse(TEXT("an integer for a Float column is refused"), Rows.AddRow({ 7LL, 3, 0.5, 1 }));
    TestFalse(TEXT("a double for an Integer column is refused"), Rows.AddRow({ 7.0, 3.0, 0.5, 1 }));
    TestFalse(TEXT("a row with a value missing is refused"), Rows.AddRow({ 7LL, 3.0, 0.5 }));
    TestEqual(TEXT("...and none of them was added"), Rows.NumRows(), 3);
    TestTrue(TEXT("a value knows its own type"), FSensorRowValue(1).Type == ESensorRowValueType::Integer
        && FSensorRowValue(1.0f).Type == ESensorRowValueType::Float && FSensorRowValue(1.0).Type == ESensorRowValueType::Float
        && FSensorRowValue(1LL).Type == ESensorRowValueType::Integer);

    const FSensorPayloadRef Payload = FSensorPayload::MakeRows(MoveTemp(Rows));
    TestTrue(TEXT("a rows payload: kind Rows, Num() = the rows, never deferred"),
        Payload->GetKind() == ESensorRecordKind::Rows && Payload->Num() == 3 && !Payload->IsDeferred());
    TestTrue(TEXT("no pixel tag and no data tag go with it but None"),
        IsPixelEncodingOfKind(ESensorPixelEncoding::None, ESensorRecordKind::Rows)
        && !IsPixelEncodingOfKind(ESensorPixelEncoding::Gray8, ESensorRecordKind::Rows)
        && IsDataEncodingOfKind(ESensorDataEncoding::None, ESensorRecordKind::Rows)
        && !IsDataEncodingOfKind(ESensorDataEncoding::LidarPointsCsv, ESensorRecordKind::Rows));
    return true;
}

// ----------------------------------------------------------------------------
// (r2) The file sink keeps a table's file from Rows records, for any table
// ----------------------------------------------------------------------------
//
// Two tables with different columns go through the SAME code (RS ADR-0040 decision 4: if they
// could not, the row record would be the wrong shape). Driven with hand-built records on a plain
// test sensor — no IMU, no DVS: what is held here is the sink's.
//   - text: the header once, then a line per row, in order;
//   - buffering: FlushEveryRecords, a synchronous record, the close;
//   - the account the Emit result carries (rows in the file / pending);
//   - a record with no rows opens the table: the header is written at once;
//   - starting a file: outside any session every open starts it again; inside a running session
//     the first open starts it and a later one APPENDS; the next session starts it again.
// (A failing file — the retry, the cap, rows kept past a close — is held by the IMU's file tests,
// which now run through this code: RealisticSensors.WorldSubsystem.Takeover.Imu*.)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkRowsTableFileTest,
    "RealisticSensors.Sink.RowsBecomeTheTableFile",
    TestFlags)

bool FRSSinkRowsTableFileTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FString OutDir = SinkTestDir() / TEXT("RowsTable");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Manual);
    Sensor->GetCommonSettings().OutputPath = OutDir;
    Sensor->GetCommonSettings().Sinks = { FName(RS::FileSinkName) };
    const FName Files(RS::FileSinkName);

    struct FSpec { ESensorRowTable Table; const TCHAR* Stem; TArray<FSensorRowColumn> Columns; };
    const FSpec A = { ESensorRowTable::ImuSamples, TEXT("table_a"),
        { FSensorRowColumn::Integer(TEXT("n")), FSensorRowColumn::Float(TEXT("v"), 6) } };
    const FSpec B = { ESensorRowTable::DvsDiagnostic, TEXT("table_b"),
        { FSensorRowColumn::Integer(TEXT("frame")), FSensorRowColumn::Float(TEXT("x"), 8), FSensorRowColumn::Integer(TEXT("k")) } };

    // One record of a table: N rows numbered from First (none when N = 0).
    auto Emit = [&](const FSpec& Spec, int32 First, int32 N, int32 FlushEvery, bool bSynchronous, bool bCloses, uint64 SessionKey = 0)
    {
        FSensorRows Rows;
        Rows.Columns = Spec.Columns;
        for (int32 i = First; i < First + N; ++i)
        {
            if (Spec.Columns.Num() == 2) { Rows.AddRow({ i, 0.5 * i }); }
            else                         { Rows.AddRow({ i, 0.25 * i, 10 * i }); }
        }
        const FSensorTimingInfo Timing = MakeTiming(First, 1000 + First);
        FSensorOutputRecord Record = FSensorOutput::MakeRowsRecord(*Sensor, N > 0 ? &Timing : nullptr, Spec.Table, Spec.Stem, MoveTemp(Rows));
        Record.TableFile.FlushEveryRecords = FlushEvery;
        Record.bSynchronous = bSynchronous;
        Record.bClosesTable = bCloses;
        Record.SessionKey = SessionKey;   // as a sensor a session holds stamps its records
        return FSensorOutput::Emit(*Sensor, Record);
    };
    auto Text = [&OutDir](const FSpec& Spec)
    {
        FString Content;
        return FFileHelper::LoadFileToString(Content, *(OutDir / FString(Spec.Stem) + TEXT(".csv"))) ? Content : FString(TEXT("<no file>"));
    };
    auto Account = [this, &Files](const TCHAR* What, const FSensorEmitResult& Result, int64 Written, int64 Pending)
    {
        const FSensorTableAccount* Got = Result.FindTableAccount(Files);
        TestTrue(FString::Printf(TEXT("%s: the file sink's account is %lld written, %lld pending, 0 dropped (got %lld, %lld, %lld)"),
                What, Written, Pending, Got ? Got->RowsWritten : -1, Got ? Got->RowsPending : -1, Got ? Got->RowsDropped : -1),
            Result.WasAcceptedBy(Files) && Got && Got->RowsWritten == Written && Got->RowsPending == Pending && Got->RowsDropped == 0);
    };

    // ---- no session: buffering, a synchronous record, the close ----
    Account(TEXT("A row 0, flush every 2"), Emit(A, 0, 1, /*FlushEvery*/ 2, false, false), 0, 1);
    TestEqual(TEXT("one record of two: buffered, no file yet"), Text(A), FString(TEXT("<no file>")));
    Account(TEXT("A row 1"), Emit(A, 1, 1, 2, false, false), 2, 0);
    TestEqual(TEXT("the second record writes both rows under the header"), Text(A), FString(TEXT("n,v\n0,0.000000\n1,0.500000\n")));
    Account(TEXT("A row 2, synchronous"), Emit(A, 2, 1, 2, /*bSynchronous*/ true, false), 3, 0);
    TestEqual(TEXT("a synchronous record is written at once, appended, with no second header"), Text(A),
        FString(TEXT("n,v\n0,0.000000\n1,0.500000\n2,1.000000\n")));
    Account(TEXT("A rows 3-4 in one record, never flushed by count"), Emit(A, 3, 2, /*FlushEvery*/ 0, false, false), 3, 2);
    Account(TEXT("A closed"), Emit(A, 0, 0, 0, false, /*bCloses*/ true), 5, 0);
    TestEqual(TEXT("the close writes what was buffered"), Text(A),
        FString(TEXT("n,v\n0,0.000000\n1,0.500000\n2,1.000000\n3,1.500000\n4,2.000000\n")));
    TestTrue(TEXT("a close with no table open is accepted and changes nothing"),
        Emit(A, 0, 0, 0, false, true).WasAcceptedBy(Files) && Text(A).EndsWith(TEXT("4,2.000000\n")));

    // Outside any session a new open STARTS the file again (nothing owns it: the FIXME in
    // FFileSink::ClaimTableFile).
    Account(TEXT("A reopened outside a session"), Emit(A, 7, 1, 1, false, false), 1, 0);
    TestEqual(TEXT("...the file is started again"), Text(A), FString(TEXT("n,v\n7,3.500000\n")));
    Emit(A, 0, 0, 0, false, true);

    // ---- the other table, other columns, the same code: opened by a record with no rows ----
    Account(TEXT("B opened with no row"), Emit(B, 0, 0, 1, false, false), 0, 0);
    TestEqual(TEXT("a record with no rows opens the table: its header is on disk at once"), Text(B), FString(TEXT("frame,x,k\n")));
    Account(TEXT("B row 1"), Emit(B, 1, 1, 1, false, false), 1, 0);
    Account(TEXT("B row 2"), Emit(B, 2, 1, 1, false, false), 2, 0);
    TestEqual(TEXT("its rows follow, each as it comes"), Text(B), FString(TEXT("frame,x,k\n1,0.25000000,10\n2,0.50000000,20\n")));
    Emit(B, 0, 0, 1, false, true);

    // ---- inside a running session: started once, then appended to ----
    const FSensorSinkSession Session{ OutDir, TEXT("rows-test"), /*SessionKey*/ 9001, /*OwnerKey*/ 90 };
    FSensorOutput::NotifySessionStarted({ Files }, Sensor, Session);
    Emit(A, 10, 1, 1, false, false, Session.SessionKey);
    TestEqual(TEXT("a session's first open starts the file, whatever was there"), Text(A), FString(TEXT("n,v\n10,5.000000\n")));
    Emit(A, 0, 0, 0, false, true, Session.SessionKey);
    Account(TEXT("A reopened in the same session"), Emit(A, 11, 1, 1, false, false, Session.SessionKey), 1, 0);
    TestEqual(TEXT("a later open in the SAME session appends, with no second header"), Text(A),
        FString(TEXT("n,v\n10,5.000000\n11,5.500000\n")));
    Emit(A, 0, 0, 0, false, true, Session.SessionKey);
    FSensorOutput::NotifySessionEnded({ Files }, Sensor, Session);

    // ---- the next session in the same folder starts the file again ----
    const FSensorSinkSession Next{ OutDir, TEXT("rows-test"), /*SessionKey*/ 9002, /*OwnerKey*/ 90 };
    FSensorOutput::NotifySessionStarted({ Files }, Sensor, Next);
    Emit(A, 20, 1, 1, false, false, Next.SessionKey);
    TestEqual(TEXT("a new session starts the file again"), Text(A), FString(TEXT("n,v\n20,10.000000\n")));
    Emit(A, 0, 0, 0, false, true, Next.SessionKey);
    FSensorOutput::NotifySessionEnded({ Files }, Sensor, Next);

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (r2b) Sessions and tables: claims, tables left open, rows kept after a failed write
// ----------------------------------------------------------------------------

namespace
{
    /** A plain test sensor writing the two-column table "t.csv" under Dir through the file sink,
     *  one record at a time, stamped with the session a test says it is in. */
    struct FTableDriver
    {
        UTestSensor* Sensor;
        FString Dir;

        /** N rows numbered from First (none when N = 0). FlushEvery: the record's
         *  FlushEveryRecords hint when >= 0 (0 = the sink writes only when asked to), else the
         *  hint's default. */
        FSensorEmitResult Emit(uint64 SessionKey, int32 First, int32 N, bool bSynchronous = true, bool bCloses = false,
            int32 FlushEvery = INDEX_NONE) const
        {
            FSensorRows Rows;
            Rows.Columns = { FSensorRowColumn::Integer(TEXT("n")), FSensorRowColumn::Float(TEXT("v"), 1) };
            for (int32 i = First; i < First + N; ++i) { Rows.AddRow({ i, 0.5 * i }); }
            const FSensorTimingInfo Timing = MakeTiming(First, 1000 + First);
            FSensorOutputRecord Record = FSensorOutput::MakeRowsRecord(*Sensor, N > 0 ? &Timing : nullptr,
                ESensorRowTable::ImuSamples, TEXT("t"), MoveTemp(Rows));
            Record.bSynchronous = bSynchronous;
            Record.bClosesTable = bCloses;
            Record.SessionKey = SessionKey;
            if (FlushEvery >= 0) { Record.TableFile.FlushEveryRecords = FlushEvery; }
            return FSensorOutput::Emit(*Sensor, Record);
        }
        /** One row the sink BUFFERS: not synchronous, and no flush interval. */
        FSensorEmitResult EmitBuffered(uint64 SessionKey, int32 Row) const { return Emit(SessionKey, Row, 1, false, false, 0); }
        FSensorEmitResult Close(uint64 SessionKey) const { return Emit(SessionKey, 0, 0, false, true); }
        FString Path() const { return Dir / TEXT("t.csv"); }
        /** The file, with " | " for newlines; "<no file>" when there is none. */
        FString Text() const
        {
            FString Content;
            return FFileHelper::LoadFileToString(Content, *Path()) ? Content.Replace(TEXT("\n"), TEXT(" | ")) : FString(TEXT("<no file>"));
        }
    };

    FTableDriver MakeTableDriver(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Leaf)
    {
        FTableDriver Driver;
        Driver.Dir = SinkTestDir() / Leaf;
        IFileManager::Get().DeleteDirectory(*Driver.Dir, /*RequireExists*/ false, /*Tree*/ true);
        Driver.Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Manual);
        Driver.Sensor->GetCommonSettings().OutputPath = Driver.Dir;
        Driver.Sensor->GetCommonSettings().Sinks = { FName(RS::FileSinkName) };
        return Driver;
    }
}

// Two sessions can share a folder: two controllers do by default. The file sink kept its claims
// per FOLDER, so the second session starting wiped the first one's, and its ending removed them —
// and a sensor of the first, replaced under the same name, then started its table's file again,
// over the rows already written: the one case the claim exists for. The claims are each
// session's own.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkTableClaimsPerSessionTest,
    "RealisticSensors.Sink.TableClaimsAreEachSessionsOwn",
    TestFlags)

bool FRSSinkTableClaimsPerSessionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FTableDriver T = MakeTableDriver(Fx, TEXT("ClaimsPerSession"));
    const TArray<FName> Files = { FName(RS::FileSinkName) };
    // One folder, two sessions of two owners (two controllers on one output path).
    const FSensorSinkSession A{ T.Dir, FString(), /*SessionKey*/ 1001, /*OwnerKey*/ 11 };
    const FSensorSinkSession B{ T.Dir, FString(), /*SessionKey*/ 1002, /*OwnerKey*/ 12 };

    FSensorOutput::NotifySessionStarted(Files, T.Sensor, A);
    T.Emit(A.SessionKey, 0, 1);
    T.Close(A.SessionKey);                       // the sensor leaves session A (detached)
    TestEqual(TEXT("A's sensor started the file"), T.Text(), FString(TEXT("n,v | 0,0.0 | ")));

    FSensorOutput::NotifySessionStarted(Files, T.Sensor, B);   // the other controller starts
    T.Emit(A.SessionKey, 1, 1);                  // A's replacement, same name, same file
    TestEqual(TEXT("B starting did not clear A's claim: the replacement APPENDS"), T.Text(),
        FString(TEXT("n,v | 0,0.0 | 1,0.5 | ")));
    T.Close(A.SessionKey);

    FSensorOutput::NotifySessionEnded(Files, T.Sensor, B);     // ...and stops, while A runs
    T.Emit(A.SessionKey, 2, 1);                  // replaced once more
    TestEqual(TEXT("B ending did not remove A's claim: the replacement still appends"), T.Text(),
        FString(TEXT("n,v | 0,0.0 | 1,0.5 | 2,1.0 | ")));
    T.Close(A.SessionKey);
    FSensorOutput::NotifySessionEnded(Files, T.Sensor, A);

    IFileManager::Get().DeleteDirectory(*T.Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// A table belongs to the session it was opened in. The DVS closed its diagnostic table only at
// init, shutdown and an export-path CHANGE, so a controller stopped and started on a fixed
// folder — or a world session restarted under the same name — found the table still open, and
// the second session's rows, numbered from 0 again, were appended to the first session's file.
// The sink does not depend on the emitter closing: the table goes with its session, and rows
// from another session start the file again.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkTableLeftOpenTest,
    "RealisticSensors.Sink.TableLeftOpenDoesNotOutliveItsSession",
    TestFlags)

bool FRSSinkTableLeftOpenTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FTableDriver T = MakeTableDriver(Fx, TEXT("TableLeftOpen"));
    const TArray<FName> Files = { FName(RS::FileSinkName) };
    const FName FileSink(RS::FileSinkName);
    auto Written = [&FileSink](const FSensorEmitResult& Result)
    {
        const FSensorTableAccount* Account = Result.FindTableAccount(FileSink);
        return Account ? Account->RowsWritten : -1;
    };

    // Session 1: row 0 is written, row 1 is BUFFERED in the sink (not synchronous, no flush
    // interval), and the emitter never closes its table.
    const FSensorSinkSession One{ T.Dir, FString(), /*SessionKey*/ 2001, /*OwnerKey*/ 21 };
    FSensorOutput::NotifySessionStarted(Files, T.Sensor, One);
    T.Emit(One.SessionKey, 0, 1);
    T.EmitBuffered(One.SessionKey, 1);
    TestEqual(TEXT("precondition: row 1 is buffered, not on disk"), T.Text(), FString(TEXT("n,v | 0,0.0 | ")));
    FSensorOutput::NotifySessionEnded(Files, T.Sensor, One);
    TestEqual(TEXT("a row still buffered at the session's end is on disk when the end notification returns"),
        T.Text(), FString(TEXT("n,v | 0,0.0 | 1,0.5 | ")));

    // Stop / Start on the same folder: session 2's rows are numbered from 0 again.
    const FSensorSinkSession Two{ T.Dir, FString(), /*SessionKey*/ 2002, /*OwnerKey*/ 21 };
    FSensorOutput::NotifySessionStarted(Files, T.Sensor, Two);
    TestEqual(TEXT("session 2's first row is the first of a NEW open (its account starts at 1 written)"),
        Written(T.Emit(Two.SessionKey, 0, 1)), static_cast<int64>(1));
    TestEqual(TEXT("...and the file is started again: one header, the row from 0"), T.Text(), FString(TEXT("n,v | 0,0.0 | ")));

    // No end notification for session 2 (sessions are not guaranteed balanced), a row of it still
    // buffered — and its OWNER starts session 3. An owner runs one session at a time: session 2
    // is over, and its table is written out and closed there and then.
    T.EmitBuffered(Two.SessionKey, 1);
    TestEqual(TEXT("precondition: session 2's row 1 is buffered, not on disk"), T.Text(), FString(TEXT("n,v | 0,0.0 | ")));
    const FSensorSinkSession Three{ T.Dir, FString(), /*SessionKey*/ 2003, /*OwnerKey*/ 21 };
    FSensorOutput::NotifySessionStarted(Files, T.Sensor, Three);
    TestEqual(TEXT("its owner's next session start ends the session that never said so: the buffered row is on disk"),
        T.Text(), FString(TEXT("n,v | 0,0.0 | 1,0.5 | ")));
    T.Emit(Three.SessionKey, 0, 1);
    TestEqual(TEXT("...and session 3 starts the file again"), T.Text(), FString(TEXT("n,v | 0,0.0 | ")));

    // ANOTHER owner's session in the folder ends nobody's: session 3's buffered row stays
    // buffered, its table open.
    T.EmitBuffered(Three.SessionKey, 1);
    const FSensorSinkSession Other{ T.Dir, FString(), /*SessionKey*/ 2004, /*OwnerKey*/ 22 };
    FSensorOutput::NotifySessionStarted(Files, T.Sensor, Other);
    TestEqual(TEXT("another owner's session start does not end session 3"), T.Text(), FString(TEXT("n,v | 0,0.0 | ")));
    // Rows for the file from another session than the open table's (here: from none — the sensor
    // is captured outside any) close that table, written out, and start the file again.
    T.Emit(0, 5, 1);
    TestEqual(TEXT("rows from outside the open table's session start the file again"), T.Text(), FString(TEXT("n,v | 5,2.5 | ")));
    T.Close(0);
    FSensorOutput::NotifySessionEnded(Files, T.Sensor, Other);
    FSensorOutput::NotifySessionEnded(Files, T.Sensor, Three);

    IFileManager::Get().DeleteDirectory(*T.Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// Rows whose final write failed are kept for their file and retried. A later open that appends to
// that file wrote its own rows at once while the kept ones waited out their retry interval: they
// landed AFTER rows emitted later. Now the open takes them over and writes them first, in one
// write. And kept rows are given up — said once, and counted in the next open's account — when
// their owner starts a new session in the folder (the folder starts again; a fresh start may
// have deleted it).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkKeptRowsOrderTest,
    "RealisticSensors.Sink.KeptRowsAreWrittenBeforeLaterRows",
    TestFlags)

bool FRSSinkKeptRowsOrderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FTableDriver T = MakeTableDriver(Fx, TEXT("KeptRows"));
    const TArray<FName> Files = { FName(RS::FileSinkName) };
    const FName FileSink(RS::FileSinkName);
    auto Account = [&FileSink](const FSensorEmitResult& Result)
    {
        const FSensorTableAccount* Got = Result.FindTableAccount(FileSink);
        return Got ? FString::Printf(TEXT("written %lld, pending %lld, dropped %lld"), Got->RowsWritten, Got->RowsPending, Got->RowsDropped)
                   : FString(TEXT("<no account>"));
    };
    const FSensorSinkSession One{ T.Dir, FString(), /*SessionKey*/ 3001, /*OwnerKey*/ 31 };
    FSensorOutput::NotifySessionStarted(Files, T.Sensor, One);
    T.Emit(One.SessionKey, 0, 1);
    TestEqual(TEXT("precondition: the header and row 0 are on disk"), T.Text(), FString(TEXT("n,v | 0,0.0 | ")));

    // The file cannot be written: row 1 is kept, and still unwritten when its table closes.
    // NOTE: the write is made to fail by holding the file open for reading WITHOUT write sharing.
    // That is a Windows share lock; where open handles do not exclude writers (POSIX) there is no
    // failing write to test with, and the test fails on its setup: a pass there would have checked nothing.
    IPlatformFile& Platform = FPlatformFileManager::Get().GetPlatformFile();
    IFileHandle* Held = Platform.OpenRead(*T.Path(), /*bAllowWrite*/ false);
    if (!TestNotNull(TEXT("precondition: the file is held open"), Held))
    {
        return false;
    }
    if (IFileHandle* Probe = Platform.OpenWrite(*T.Path(), /*bAppend*/ true, /*bAllowRead*/ true))
    {
        delete Probe;
        delete Held;
        T.Close(One.SessionKey);
        FSensorOutput::NotifySessionEnded(Files, T.Sensor, One);
        IFileManager::Get().DeleteDirectory(*T.Dir, /*RequireExists*/ false, /*Tree*/ true);
        AddError(TEXT("FIXTURE: a file held open for reading without write sharing can still be written on this "
                      "platform, so no table write can be made to fail and nothing about kept rows was tested. The "
                      "test needs a platform whose open handles exclude writers (Windows)."));
        return false;
    }
    // Two failure streaks (one Error each), and one drop.
    AddExpectedErrorPlain(TEXT("FileSink: Failed to write"), EAutomationExpectedErrorFlags::Contains, 2);
    AddExpectedErrorPlain(TEXT("superseded by a new session in the same folder"), EAutomationExpectedErrorFlags::Contains, 1);
    // Expected, the held file being the point: each close leaves its row kept (Warning, twice), and
    // the first streak's rows land on the retry after two failures (the Warning with the count).
    AddExpectedMessagePlain(TEXT("table closed with 1 row(s) not yet written"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 2);
    AddExpectedMessagePlain(TEXT("written after 2 failed attempt(s)"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    T.Emit(One.SessionKey, 1, 1);
    TestEqual(TEXT("the close could not write row 1: its account says pending"), Account(T.Close(One.SessionKey)),
        FString(TEXT("written 1, pending 1, dropped 0")));
    delete Held;

    // A later open of the same file in the same session (it appends): row 2 must not overtake row 1.
    TestEqual(TEXT("the new open's row waits behind the kept one (the file's retry interval)"),
        Account(T.Emit(One.SessionKey, 2, 1)), FString(TEXT("written 0, pending 1, dropped 0")));
    TestEqual(TEXT("...so nothing is on disk out of order"), T.Text(), FString(TEXT("n,v | 0,0.0 | ")));
    RS::AdvanceRetryClockForTest(FFileSink::TableRetryInterval_s + 0.1);
    TestEqual(TEXT("the next row lands all three; the account counts this open's two"),
        Account(T.Emit(One.SessionKey, 3, 1)), FString(TEXT("written 2, pending 0, dropped 0")));
    TestEqual(TEXT("rows 1, 2, 3 are in the file in the order they were emitted"), T.Text(),
        FString(TEXT("n,v | 0,0.0 | 1,0.5 | 2,1.0 | 3,1.5 | ")));

    // Kept rows again — and then the owner starts a new session in the same folder.
    Held = FPlatformFileManager::Get().GetPlatformFile().OpenRead(*T.Path(), /*bAllowWrite*/ false);
    if (!TestNotNull(TEXT("precondition: the file is held open again"), Held))
    {
        return false;
    }
    T.Emit(One.SessionKey, 4, 1);
    T.Close(One.SessionKey);
    delete Held;
    FSensorOutput::NotifySessionEnded(Files, T.Sensor, One);

    const FSensorSinkSession Two{ T.Dir, FString(), /*SessionKey*/ 3002, /*OwnerKey*/ 31 };
    FSensorOutput::NotifySessionStarted(Files, T.Sensor, Two);          // row 4 is dropped here (the Error)
    TestEqual(TEXT("the new session's first open counts the row that was given up"),
        Account(T.Emit(Two.SessionKey, 0, 1)), FString(TEXT("written 1, pending 0, dropped 1")));
    TestEqual(TEXT("...and its file holds the new session's row only"), T.Text(), FString(TEXT("n,v | 0,0.0 | ")));
    T.Close(Two.SessionKey);
    FSensorOutput::NotifySessionEnded(Files, T.Sensor, Two);

    IFileManager::Get().DeleteDirectory(*T.Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (r3) An IMU capture is one row of the table "IMU samples"
// ----------------------------------------------------------------------------
//
// The IMU buffered its CSV rows as text and wrote imu_data.csv itself, so the file reached the
// disk whatever the sink list said. A capture is now a Rows record of typed VALUES; the file sink
// keeps the file. Two passes: a recording sink alone — the records, and no file — then with
// "files": the same rows as the CSV on disk, and rows_written from the file sink's account.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkRowsFromIMUTest,
    "RealisticSensors.Sink.RowsFromIMU",
    TestFlags)

bool FRSSinkRowsFromIMUTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_imu_rows"));
    const FString OutDir = SinkTestDir() / TEXT("IMURows");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Imu->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Imu->GetCommonSettings().bExportFrameMetadata = false;
    Imu->GetCommonSettings().bExportConfigMetadata = false;
    Imu->FlushInterval = 3;
    Imu->MaxBufferedRows = 50;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    ISensorInterface* Sensor = Imu;   // the lifecycle is public on the interface

    const TCHAR* ColumnNames[] = { TEXT("capture_start_ns"), TEXT("capture_end_ns"), TEXT("accel_x"), TEXT("accel_y"),
        TEXT("accel_z"), TEXT("gyro_x"), TEXT("gyro_y"), TEXT("gyro_z"), TEXT("hold") };
    auto TableRecords = [&Fake]()
    {
        return Fake->Records.FilterByPredicate([](const FSensorOutputRecord& R) { return R.GetKind() == ESensorRecordKind::Rows; });
    };
    auto SessionStat = [Imu](const TCHAR* Key)
    {
        return static_cast<int64>(Imu->SessionStatsToJson()->GetNumberField(Key));
    };

    // ---- pass 1: the recording sink alone ----
    Imu->GetCommonSettings().Sinks = { Fake.Name };
    Sensor->InitializeSensor();
    // Three samples: an instant, then two windows; the third is a synchronous capture.
    FSensorTimingInfo Sync = FSensorTimingInfo::AtCapture(2, 5.25, 5125000000LL);
    Sync.bSynchronous = true;
    Imu->PerformCapture(FSensorTimingInfo::AtCapture(0, 5.0, INDEX_NONE));
    Imu->PerformCapture(FSensorTimingInfo::AtCapture(1, 5.125, 5000000000LL));
    Imu->PerformCapture(Sync);
    {
        const TArray<FSensorOutputRecord> Rows = TableRecords();
        if (!TestEqual(TEXT("[fake] one Rows record per capture"), Rows.Num(), 3))
        {
            Sensor->ShutdownSensor();
            return false;
        }
        const int64 WantStart[] = { 5000000000LL, 5000000000LL, 5125000000LL };
        const int64 WantEnd[] = { 5000000000LL, 5125000000LL, 5250000000LL };
        for (int32 i = 0; i < 3; ++i)
        {
            const FSensorOutputRecord& R = Rows[i];
            const FString L = FString::Printf(TEXT("[fake] row record %d"), i);
            TestTrue(L + TEXT(": the table \"IMU samples\", named imu_data.csv"), R.Table == ESensorRowTable::ImuSamples
                && R.FileStem == TEXT("imu_data") && R.Extension == TEXT("csv") && R.Channel.IsEmpty()
                && R.GetRelativeFilePath() == TEXT("imu_data.csv"));
            TestTrue(L + TEXT(": no pixel tag, no data tag, no camera"), R.Encoding == ESensorPixelEncoding::None
                && R.DataEncoding == ESensorDataEncoding::None && !R.CameraIntrinsics.IsSet());
            TestEqual(L + TEXT(": sensor"), R.SensorName, Imu->GetSensorName());
            TestEqual(L + TEXT(": host"), R.HostName, FRsNameRegistry::NameForLookup(Fx.HostActor));
            TestEqual(L + TEXT(": export folder"), R.ExportBasePath, Imu->GetExportBasePath());
            TestEqual(L + TEXT(": frame number"), R.FrameNumber, static_cast<int64>(i));
            TestEqual(L + TEXT(": capture start = the sample's window start"), R.CaptureStartNs, WantStart[i]);
            TestEqual(L + TEXT(": capture end = the sample"), R.CaptureEndNs, WantEnd[i]);
            TestTrue(L + TEXT(": the IMU's FlushInterval and MaxBufferedRows ride the record"),
                R.TableFile.FlushEveryRecords == 3 && R.TableFile.MaxBufferedRows == 50);
            TestEqual(L + TEXT(": synchronous exactly when its capture was"), R.bSynchronous, i == 2);
            TestFalse(L + TEXT(": does not close the table"), R.bClosesTable);

            const FSensorRows& Table = R.Payload->GetRows();
            if (!TestTrue(L + TEXT(": nine columns, one row"), Table.Columns.Num() == 9 && Table.NumRows() == 1))
            {
                continue;
            }
            for (int32 Col = 0; Col < 9; ++Col)
            {
                const bool bInteger = Col <= 1 || Col == 8;
                TestTrue(FString::Printf(TEXT("%s: column %d is %s, %s"), *L, Col, ColumnNames[Col], bInteger ? TEXT("an integer") : TEXT("a float with 6 decimals")),
                    Table.Columns[Col].Name == ColumnNames[Col]
                    && Table.Columns[Col].Type == (bInteger ? ESensorRowValueType::Integer : ESensorRowValueType::Float)
                    && (bInteger || Table.Columns[Col].Decimals == 6));
            }
            // VALUES, not text: the times as integers, the reading as the doubles the sensor holds.
            TestEqual(L + TEXT(": capture_start_ns, an integer"), Table.Values[0].Integer, WantStart[i]);
            TestEqual(L + TEXT(": capture_end_ns, an integer"), Table.Values[1].Integer, WantEnd[i]);
            TestEqual(L + TEXT(": hold = 0"), Table.Values[8].Integer, static_cast<int64>(0));
            if (i == 2)
            {
                TestTrue(L + TEXT(": the reading is the sensor's, number for number"),
                    Table.Values[2].Float == Imu->CurrentReading.Accelerometer.X && Table.Values[3].Float == Imu->CurrentReading.Accelerometer.Y
                    && Table.Values[4].Float == Imu->CurrentReading.Accelerometer.Z && Table.Values[5].Float == Imu->CurrentReading.Gyroscope.X
                    && Table.Values[6].Float == Imu->CurrentReading.Gyroscope.Y && Table.Values[7].Float == Imu->CurrentReading.Gyroscope.Z);
                // A static sensor: gravity on +Z, exactly, and nothing else.
                TestTrue(FString::Printf(TEXT("%s: a static IMU reads gravity (accel_z %.9f)"), *L, Table.Values[4].Float),
                    Table.Values[2].Float == 0.0 && Table.Values[3].Float == 0.0
                    && Table.Values[4].Float == static_cast<double>(Imu->Config.GravityMagnitude));
            }
        }
        TestTrue(TEXT("[fake] no file sink in the list: rows_written and rows_dropped are 0"),
            SessionStat(TEXT("rows_written")) == 0 && SessionStat(TEXT("rows_dropped")) == 0);
    }
    Sensor->OnRecordingSessionEnded();
    {
        const TArray<FSensorOutputRecord> Rows = TableRecords();
        if (TestEqual(TEXT("[fake] the session's end emits one more record"), Rows.Num(), 4))
        {
            const FSensorOutputRecord& Close = Rows.Last();
            TestTrue(TEXT("[fake] ...which closes the table and carries no row, no frame"),
                Close.bClosesTable && Close.Table == ESensorRowTable::ImuSamples && Close.Payload->Num() == 0 && !Close.HasFrame()
                && Close.FileStem == TEXT("imu_data"));
        }
    }
    Sensor->OnRecordingSessionEnded();
    TestEqual(TEXT("[fake] a second end with no row since closes nothing"), TableRecords().Num(), 4);
    Sensor->ShutdownSensor();
    const TArray<FString> OnDisk = FilesUnder(OutDir);
    TestEqual(FString::Printf(TEXT("[fake] a list without \"files\" writes NO imu_data.csv (found: %s)"),
        *FString::Join(OnDisk, TEXT(", "))), OnDisk.Num(), 0);

    // ---- pass 2: with "files" — the same rows are the CSV, and the account is the file sink's ----
    Fake->Records.Reset();
    Imu->GetCommonSettings().Sinks = { Fake.Name, FName(RS::FileSinkName) };
    Sensor->InitializeSensor();
    Imu->PerformCapture(FSensorTimingInfo::AtCapture(0, 6.0, INDEX_NONE));
    Imu->PerformCapture(FSensorTimingInfo::AtCapture(1, 6.125, 6000000000LL));
    const FString CsvPath = Imu->GetExportBasePath() / TEXT("imu_data.csv");
    TestFalse(TEXT("[fake+files] two rows of a FlushInterval of 3: buffered by the file sink, no file yet"),
        IFileManager::Get().FileExists(*CsvPath));
    TestEqual(TEXT("[fake+files] ...so rows_written is 0 so far"), SessionStat(TEXT("rows_written")), static_cast<int64>(0));
    Imu->PerformCapture(FSensorTimingInfo::AtCapture(2, 6.25, 6125000000LL));
    TestEqual(TEXT("[fake+files] the third row reaches FlushInterval: rows_written is 3"), SessionStat(TEXT("rows_written")), static_cast<int64>(3));
    Imu->PerformCapture(FSensorTimingInfo::AtCapture(3, 6.375, 6250000000LL));
    Sensor->OnRecordingSessionEnded();   // the close writes the fourth row
    TestTrue(TEXT("[fake+files] after the session's end: rows_written 4, rows_dropped 0"),
        SessionStat(TEXT("rows_written")) == 4 && SessionStat(TEXT("rows_dropped")) == 0);
    {
        FString Want = TEXT("capture_start_ns,capture_end_ns,accel_x,accel_y,accel_z,gyro_x,gyro_y,gyro_z,hold\n");
        for (const FSensorOutputRecord& R : TableRecords())
        {
            const FSensorRows& Table = R.Payload->GetRows();
            for (int32 Row = 0; Row < Table.NumRows(); ++Row) { Want += Table.RowLine(Row) + TEXT("\n"); }
        }
        FString Got;
        TestTrue(TEXT("[fake+files] imu_data.csv is on disk"), FFileHelper::LoadFileToString(Got, *CsvPath));
        TestEqual(TEXT("[fake+files] ...the header and the four records' rows, as text"), Got, Want);
        // A static IMU's row, written out: the window, gravity with six decimals, no rotation, no hold.
        TestTrue(FString::Printf(TEXT("[fake+files] the second line, by hand (file: %s)"), *Got.Replace(TEXT("\n"), TEXT(" | "))),
            Got.Contains(TEXT("\n6000000000,6125000000,0.000000,0.000000,9.806650,0.000000,0.000000,0.000000,0\n")));
    }

    // ---- a refused row ----
    // A row that does not fit the table's columns cannot be handed to any sink. It is not only an
    // Error in the log: it is in rows_dropped, where a lost row is read. (Production passes the
    // table's own columns; here the first is a Float, and the IMU gives it an integer.)
    {
        Imu->GetCommonSettings().Sinks = { Fake.Name };   // no table is pinned to a folder here: no file sink
        Imu->ResetSessionStats();
        Fake->Records.Reset();
        TArray<FSensorRowColumn> Wrong = UIMUSensor::SampleColumns();
        Wrong[0] = FSensorRowColumn::Float(TEXT("capture_start_ns"), 6);
        AddExpectedErrorPlain(TEXT("FSensorRows::AddRow"), EAutomationExpectedErrorFlags::Contains, 2);
        Imu->EmitSample(MakeTiming(9, 9000000000), /*bSynchronous*/ false, Wrong);
        Imu->EmitSample(MakeTiming(10, 9125000000), /*bSynchronous*/ true, Wrong);
        TestEqual(TEXT("[refused] no record is emitted for a refused row"), Fake->Records.Num(), 0);
        TestEqual(TEXT("[refused] each refused row is in rows_dropped"), SessionStat(TEXT("rows_dropped")), static_cast<int64>(2));
        TestEqual(TEXT("[refused] ...and not in rows_written"), SessionStat(TEXT("rows_written")), static_cast<int64>(0));
        Imu->EmitSample(MakeTiming(11, 9250000000), /*bSynchronous*/ true, UIMUSensor::SampleColumns());
        TestTrue(TEXT("[refused] a row that fits is emitted, and counts nothing dropped"),
            TableRecords().Num() == 1 && SessionStat(TEXT("rows_dropped")) == 2);
        Imu->ResetSessionStats();
        TestEqual(TEXT("[refused] a stats reset starts the count again"), SessionStat(TEXT("rows_dropped")), static_cast<int64>(0));
    }
    Sensor->ShutdownSensor();

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (r4) The DVS diagnostic log is rows of the table "DVS diagnostic"
// ----------------------------------------------------------------------------
//
// dvs_diagnostic.csv was written by the DVS itself: a header at a capture's first frame, a row
// appended per later frame. The statistics are now a Rows record per frame, and the table is
// opened by a record with no rows, so the file sink starts the file with its header at the first
// frame as before. Driven with hand-fed HDR pixels (nothing can be read from a render target):
// every pixel goes from 0.5 to 1.0, so each pixel's log-luminance change is the same value —
// mean = min = max, standard deviation 0 — computed here with the sensor's own luminance function.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkDVSDiagnosticRowsTest,
    "RealisticSensors.Sink.RowsFromDVSDiagnostic",
    TestFlags)

bool FRSSinkDVSDiagnosticRowsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs_rows"));
    const FString OutDir = SinkTestDir() / TEXT("DVSRows");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);

    constexpr int32 W = 6, H = 4;
    UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor);
    Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Dvs->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Dvs->ImageWidth = W;
    Dvs->ImageHeight = H;
    Dvs->Config.bEnableDiagnosticLog = true;
    Fx.HostActor->AddInstanceComponent(Dvs);
    Dvs->RegisterComponent();

    TArray<FLinearColor> Dark, Bright;
    Dark.Init(FLinearColor(0.5f, 0.5f, 0.5f, 1.0f), W * H);
    Bright.Init(FLinearColor(1.0f, 1.0f, 1.0f, 1.0f), W * H);
    const float Step = DVSMath::ComputeLogLuminance(Bright[0], /*bIsHDR*/ true, Dvs->Config.bUseLogIntensity, Dvs->Config.LogEpsilon)
        - DVSMath::ComputeLogLuminance(Dark[0], /*bIsHDR*/ true, Dvs->Config.bUseLogIntensity, Dvs->Config.LogEpsilon);
    auto Frame = [](int64 Number, int64 StartNs, int64 EndNs)
    {
        FSensorTimingInfo Timing;
        Timing.FrameNumber = Number;
        Timing.CaptureStartNs = StartNs;
        Timing.CaptureEndNs = EndNs;
        return Timing;
    };
    const TCHAR* Header = TEXT("frame,n_pixels,mean_dL,std_dL,min_dL,max_dL,pos_threshold,neg_threshold");

    auto Run = [&](const TCHAR* Pass, bool bExpectFile)
    {
        Fake->Records.Reset();
        Dvs->UpdateDiagnosticLog(Frame(0, 1000, 1000), Dark);          // the first frame: no reference, no row
        if (TestEqual(FString::Printf(TEXT("[%s] the first frame emits one record"), Pass), Fake->Records.Num(), 1))
        {
            const FSensorOutputRecord& Open = Fake->Records[0];
            TestTrue(FString::Printf(TEXT("[%s] ...that opens the table \"DVS diagnostic\" (dvs_diagnostic.csv) with no row"), Pass),
                Open.GetKind() == ESensorRecordKind::Rows && Open.Table == ESensorRowTable::DvsDiagnostic
                && Open.FileStem == TEXT("dvs_diagnostic") && Open.Extension == TEXT("csv") && Open.Payload->Num() == 0
                && !Open.bClosesTable && Open.Payload->GetRows().HeaderLine() == Header
                && Open.ExportBasePath == Dvs->GetExportBasePath());
        }
        const FString CsvPath = Dvs->GetExportBasePath() / TEXT("dvs_diagnostic.csv");
        FString OnDisk;
        const bool bHasFile = FFileHelper::LoadFileToString(OnDisk, *CsvPath);
        TestEqual(FString::Printf(TEXT("[%s] the file exists after the first frame exactly when \"files\" is listed"), Pass), bHasFile, bExpectFile);
        if (bExpectFile)
        {
            TestEqual(FString::Printf(TEXT("[%s] ...holding its header and nothing else"), Pass), OnDisk, FString(Header) + TEXT("\n"));
        }

        Dvs->UpdateDiagnosticLog(Frame(1, 1000, 2000), Bright);        // every pixel brighter by Step
        Dvs->UpdateDiagnosticLog(Frame(2, 2000, 3000), Dark);          // ...and darker again
        FString Want = FString(Header) + TEXT("\n");
        if (TestEqual(FString::Printf(TEXT("[%s] one record per later frame"), Pass), Fake->Records.Num(), 3))
        {
            for (int32 i = 1; i <= 2; ++i)
            {
                const FSensorOutputRecord& R = Fake->Records[i];
                const FString L = FString::Printf(TEXT("[%s] frame %d"), Pass, i);
                TestTrue(L + TEXT(": a row of the diagnostic table, written as it comes"), R.Table == ESensorRowTable::DvsDiagnostic
                    && R.Payload->Num() == 1 && R.TableFile.FlushEveryRecords == 1 && !R.bClosesTable);
                TestTrue(L + TEXT(": the frame and its window"), R.FrameNumber == i && R.CaptureStartNs == i * 1000 && R.CaptureEndNs == (i + 1) * 1000);
                const FSensorRows& Table = R.Payload->GetRows();
                if (!TestTrue(L + TEXT(": eight columns"), Table.Columns.Num() == 8 && Table.HeaderLine() == Header))
                {
                    continue;
                }
                TestTrue(L + TEXT(": frame and n_pixels are integers; the statistics floats with 8 decimals, the thresholds with 6"),
                    Table.Columns[0].Type == ESensorRowValueType::Integer && Table.Columns[1].Type == ESensorRowValueType::Integer
                    && Table.Columns[2].Type == ESensorRowValueType::Float && Table.Columns[2].Decimals == 8
                    && Table.Columns[5].Decimals == 8 && Table.Columns[6].Decimals == 6 && Table.Columns[7].Decimals == 6);
                const double Sign = i == 1 ? 1.0 : -1.0;
                TestTrue(L + TEXT(": frame, n_pixels"), Table.Values[0].Integer == i && Table.Values[1].Integer == W * H);
                TestEqual(L + TEXT(": mean_dL is the uniform step"), Table.Values[2].Float, Sign * Step, 1e-9);
                TestEqual(L + TEXT(": std_dL is 0"), Table.Values[3].Float, 0.0, 1e-6);
                TestTrue(L + TEXT(": min_dL = max_dL = the step, exactly"),
                    Table.Values[4].Float == static_cast<double>(static_cast<float>(Sign) * Step) && Table.Values[5].Float == Table.Values[4].Float);
                TestTrue(L + TEXT(": the thresholds are the config's"),
                    Table.Values[6].Float == static_cast<double>(Dvs->Config.PositiveThreshold)
                    && Table.Values[7].Float == static_cast<double>(Dvs->Config.NegativeThreshold));
                Want += Table.RowLine(0) + TEXT("\n");
            }
        }
        OnDisk.Reset();
        if (bExpectFile)
        {
            TestTrue(FString::Printf(TEXT("[%s] the file is there"), Pass), FFileHelper::LoadFileToString(OnDisk, *CsvPath));
            TestEqual(FString::Printf(TEXT("[%s] ...the header and the two rows, as text"), Pass), OnDisk, Want);
        }
        // A session's end closes the table: it is that session's, and the next session's rows —
        // numbered from frame 0 again, at the same path when the folder is fixed — start the file
        // again instead of joining it.
        static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();
        TestTrue(FString::Printf(TEXT("[%s] the session's end emits a record that closes the table"), Pass),
            Fake->Records.Num() == 4 && Fake->Records.Last().bClosesTable && Fake->Records.Last().Table == ESensorRowTable::DvsDiagnostic);
        static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionEnded();
        TestEqual(FString::Printf(TEXT("[%s] ...once: a second end with the table closed emits nothing"), Pass), Fake->Records.Num(), 4);

        // The next session, same folder: frame 0 opens the table again, frame 1 is its first row.
        Dvs->UpdateDiagnosticLog(Frame(0, 5000, 5000), Dark);
        Dvs->UpdateDiagnosticLog(Frame(1, 5000, 6000), Bright);
        if (TestEqual(FString::Printf(TEXT("[%s] the next session opens the table and emits its row"), Pass), Fake->Records.Num(), 6)
            && bExpectFile)
        {
            OnDisk.Reset();
            FFileHelper::LoadFileToString(OnDisk, *CsvPath);
            TestEqual(FString::Printf(TEXT("[%s] ...into a file started again: ONE header, the row of its frame 1"), Pass), OnDisk,
                FString(Header) + TEXT("\n") + Fake->Records.Last().Payload->GetRows().RowLine(0) + TEXT("\n"));
            TestTrue(FString::Printf(TEXT("[%s] ...which is frame 1's"), Pass), Fake->Records.Last().Payload->GetRows().Values[0].Integer == 1);
        }
        Dvs->CloseDiagnosticTable();
    };

    Dvs->GetCommonSettings().Sinks = { Fake.Name };
    Run(TEXT("fake"), /*bExpectFile*/ false);
    const TArray<FString> OnDisk = FilesUnder(OutDir);
    TestEqual(FString::Printf(TEXT("[fake] a list without \"files\" writes NO dvs_diagnostic.csv (found: %s)"),
        *FString::Join(OnDisk, TEXT(", "))), OnDisk.Num(), 0);

    Dvs->GetCommonSettings().Sinks = { Fake.Name, FName(RS::FileSinkName) };
    Run(TEXT("fake+files"), /*bExpectFile*/ true);

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (c3d) A cube frame: six image records, one per face (RS ADR-0040 step 3)
// ----------------------------------------------------------------------------
//
// The cube is a USensorBase, not a camera-base sensor: its faces go out through the SAME record
// builder the camera base uses (FSensorOutput::EmitFrameImage), each in the channel its file was
// always written to ("<Subfolder>_<Face>"), with NO camera — the sensor as configured is not one
// pinhole (its sensor_config says "cubemap"). Each face's pixels are seeded with the face's own
// value, so a face that lands in another face's channel shows. The real gather, computing and delivery run;
// the poll is the seam (UTestPolledCubeSensor): a readback needs a renderer.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkCubeFrameRecordsTest,
    "RealisticSensors.Sink.RecordsFromCubeFrame",
    TestFlags)

bool FRSSinkCubeFrameRecordsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_cube"));

    constexpr int32 Res = 8;
    UTestPolledCubeSensor* Cube = NewObject<UTestPolledCubeSensor>(Fx.HostActor);
    Cube->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    const FString OutDir = SinkTestDir() / TEXT("CubeFrame");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Cube->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Cube->FaceResolution = Res;
    Cube->FaceSide = Res;
    Cube->Outputs = FImageOutputConfig(true, TEXT("rgb"), EImageExportFormat::JPG, 83);
    Fx.HostActor->AddInstanceComponent(Cube);
    Cube->RegisterComponent();

    // The six channels, in the order the faces are written: the names sensor_config.json states.
    const FWantImage Want[] = {
        { TEXT("rgb_PosX"), TEXT("jpg"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8Color, EImageExportFormat::JPG, 83 },
        { TEXT("rgb_NegX"), TEXT("jpg"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8Color, EImageExportFormat::JPG, 83 },
        { TEXT("rgb_PosY"), TEXT("jpg"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8Color, EImageExportFormat::JPG, 83 },
        { TEXT("rgb_NegY"), TEXT("jpg"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8Color, EImageExportFormat::JPG, 83 },
        { TEXT("rgb_PosZ"), TEXT("jpg"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8Color, EImageExportFormat::JPG, 83 },
        { TEXT("rgb_NegZ"), TEXT("jpg"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8Color, EImageExportFormat::JPG, 83 },
    };
    constexpr int32 NumFaces = UE_ARRAY_COUNT(Want);

    // One frame as its capture records it and the rendezvous hands it on once the six faces landed: gathered, computed
    // on the frame worker, and delivered at once: each face's image, then the frame's metadata naming the files.
    auto ExportFrame = [](UTestPolledCubeSensor& Sensor, const FSensorTimingInfo& Timing)
    {
        Sensor.LandedFrame = Timing.FrameNumber;
        for (FSensorTimingInfo& Face : Sensor.FaceTiming) { Face = Timing; }
        Sensor.GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);
        FReadbackFrame Frame;
        Frame.Frame = Timing.FrameNumber;
        Frame.TimingInfo = Timing;
        const bool bGathered = Sensor.GetFramePipelineForTest().GatherAndSubmitFrame(Frame);
        Sensor.GetFramePipelineForTest().FlushFrameWorker();
        return bGathered;
    };
    auto CheckFaces = [this, &Want, NumFaces](const TCHAR* Pass, const TArray<FSensorOutputRecord>& Images)
    {
        for (int32 Face = 0; Face < Images.Num() && Face < NumFaces; ++Face)
        {
            const FColor First = Images[Face].Payload->GetLdr()[0];
            TestTrue(FString::Printf(TEXT("[%s] %s holds its OWN face's pixels (R = %d)"), Pass, Want[Face].Channel, First.R),
                First == FColor(10 * (Face + 1), 20, 30, 0));
        }
    };
    auto MetadataFiles = [&Fake, Cube](bool& bOk)
    {
        const FSensorOutputRecord* Meta = FindChannel(Fake->Records, *Cube->GetCommonSettings().MetadataSubfolder);
        bOk = Meta != nullptr;
        return Meta ? ParseOutputFiles(Meta->Payload->GetText(), bOk) : TSet<FString>();
    };

    // Pass 1: the fake alone. Six records, no camera; nothing is written.
    {
        Cube->GetCommonSettings().Sinks = { Fake.Name };
        const FSensorTimingInfo Timing = MakeTiming(7, 7000000123);
        TestTrue(TEXT("[fake] the frame was exported"), ExportFrame(*Cube, Timing));

        const TArray<FSensorOutputRecord> Images = ImagesOf(Fake->Records);
        CheckImageRecords(*this, TEXT("fake"), *Cube, Fx.HostActor, Images, Want, Timing, Res, Res, /*bExpectCamera*/ false);
        CheckFaces(TEXT("fake"), Images);
        bool bOk = false;
        const TSet<FString> Listed = MetadataFiles(bOk);
        TestTrue(TEXT("[fake] no file sink listed: the metadata record's output_files parses and is empty"), bOk && Listed.Num() == 0);
        TestTrue(TEXT("[fake] the export queue is idle"), FSensorExportUtils::FlushPendingExports(10.0f));
        const TArray<FString> OnDisk = FilesUnder(OutDir);
        TestEqual(FString::Printf(TEXT("[fake] a list without \"files\" writes NO face image (found: %s)"),
            *FString::Join(OnDisk, TEXT(", "))), OnDisk.Num(), 0);
    }

    // Pass 2: fake + files. The six face files, in face order, on disk and in the frame's metadata.
    {
        Fake->Records.Reset();
        Cube->GetCommonSettings().Sinks = { Fake.Name, FName(RS::FileSinkName) };
        const FSensorTimingInfo Timing = MakeTiming(8, 8000000456);
        TestTrue(TEXT("[fake+files] the frame was exported"), ExportFrame(*Cube, Timing));

        const TArray<FSensorOutputRecord> Images = ImagesOf(Fake->Records);
        CheckImageRecords(*this, TEXT("fake+files"), *Cube, Fx.HostActor, Images, Want, Timing, Res, Res, /*bExpectCamera*/ false);
        CheckFaces(TEXT("fake+files"), Images);
        TSet<FString> WantFiles;
        for (const FWantImage& Wn : Want)
        {
            WantFiles.Add(FString::Printf(TEXT("%s/000008.%s"), Wn.Channel, Wn.Extension));
        }
        bool bOk = false;
        const TSet<FString> Listed = MetadataFiles(bOk);
        TestTrue(FString::Printf(TEXT("[fake+files] the metadata lists exactly the six face files, relative (got: %s)"),
            *FString::Join(Listed.Array(), TEXT(", "))), bOk && Listed.Num() == 6 && Listed.Difference(WantFiles).Num() == 0);
        TestTrue(TEXT("[fake+files] the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        for (const FString& Rel : WantFiles)
        {
            TestTrue(FString::Printf(TEXT("[fake+files] %s is on disk"), *Rel), IFileManager::Get().FileSize(*(OutDir / Rel)) > 0);
        }
    }

    // ---- landed later: the frame's six faces polled ticks after its capture ----
    // The gather is given a frame number and THIS tick's timing: the frame's own is the one that
    // travelled with face 0's pixels. A cube whose poll hands back frame 7 must stamp every record
    // with frame 7's number and face 0's times.
    {
        UTestPolledCubeSensor* Polled = NewObject<UTestPolledCubeSensor>(Fx.HostActor);
        Polled->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Polled->GetCommonSettings().OutputPath = OutDir;
        Polled->GetCommonSettings().Sinks = { Fake.Name };
        Polled->FaceResolution = Res;
        Polled->FaceSide = Res;
        Polled->Outputs = FImageOutputConfig(true, TEXT("rgb"), EImageExportFormat::JPG, 83);
        Fx.HostActor->AddInstanceComponent(Polled);
        Polled->RegisterComponent();
        auto Gather = [Polled](int64 FrameNumber)
        {
            FReadbackFrame Frame;
            Frame.Frame = FrameNumber;
            Frame.TimingInfo = MakeTiming(11, 11000000789);   // the tick that exports it
            const bool bGathered = Polled->GetFramePipelineForTest().GatherAndSubmitFrame(Frame);
            Polled->GetFramePipelineForTest().FlushFrameWorker();
            return bGathered;
        };

        const FSensorTimingInfo Landed = MakeTiming(7, 7000000123);
        for (int32 Face = 0; Face < NumFaces; ++Face)
        {
            // Only face 0's timing is the frame's; a face that answered with another would show.
            Polled->FaceTiming[Face] = Face == 0 ? Landed : MakeTiming(7, 7000000123 + Face);
        }
        Polled->LandedFrame = 7;
        Fake->Records.Reset();
        Polled->GetFramePipelineForTest().RecordFrame(7);
        TestTrue(TEXT("[landed later] frame 7 was exported"), Gather(7));

        const TArray<FSensorOutputRecord> Images = ImagesOf(Fake->Records);
        CheckImageRecords(*this, TEXT("landed later"), *Polled, Fx.HostActor, Images, Want, Landed, Res, Res, /*bExpectCamera*/ false);
        const FSensorOutputRecord* Meta = FindChannel(Fake->Records, *Polled->GetCommonSettings().MetadataSubfolder);
        TestTrue(TEXT("[landed later] the frame's metadata record is frame 7's too"), Meta && Meta->FrameNumber == 7
            && Meta->CaptureStartNs == Landed.CaptureStartNs && Meta->CaptureEndNs == Landed.CaptureEndNs);

        Fake->Records.Reset();
        AddExpectedMessagePlain(TEXT("did not poll decided frame"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        Polled->GetFramePipelineForTest().RecordFrame(8);
        TestFalse(TEXT("[landed later] a frame that did not poll is refused"), Gather(8));   // and a Warning: the rendezvous decided it
        TestEqual(TEXT("[landed later] a frame that did not poll emits nothing"), Fake->Records.Num(), 0);
    }

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (c3d2) A depth / optical-flow frame that lands later carries its own stamp
// ----------------------------------------------------------------------------
//
// RecordsFromDepthFrame / RecordsFromFlowFrame hand the gather one timing, the frame's own. What they
// cannot see is WHICH timing the frame's records take when there are two: the one that travelled with
// the landed pixels (the frame's own), or the fallback in FReadbackFrame — this
// tick's capture, another frame, another instant and, when the FOV changed in between, another
// camera. Free-running sessions export every frame ticks after its capture, so the wrong one
// would stamp every record of the session with a later frame's time. The poll is the seam
// (TestPolledSensors.h): it hands back frame 7 while the exporting tick is frame 9.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkLandedFrameStampTest,
    "RealisticSensors.Sink.LandedFrameCarriesItsOwnStamp",
    TestFlags)

bool FRSSinkLandedFrameStampTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_landed"));
    constexpr int32 W = 6, H = 4;
    const FString OutDir = SinkTestDir() / TEXT("LandedFrame");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);

    auto Setup = [&](UCameraSensorBase* Sensor)
    {
        Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Sensor->GetCommonSettings().OutputPath = OutDir;
        Sensor->GetCommonSettings().Sinks = { Fake.Name };
        Sensor->GetCommonSettings().bExportConfigMetadata = false;   // the frame's records only
        Sensor->ImageWidth = W;
        Sensor->ImageHeight = H;
        Sensor->FOVAngle = 60.0f;
        Fx.HostActor->AddInstanceComponent(Sensor);
        Sensor->RegisterComponent();
        Sensor->InitializeSensor();
    };
    // Frame 7 as its capture stamped it (FOV 60), and the tick that exports it: frame 9, a later
    // instant, the FOV changed to 100 in between.
    auto LandedTiming = [](UCameraSensorBase* Sensor)
    {
        FSensorTimingInfo Timing = MakeTiming(7, 7000000123);
        Timing.CameraIntrinsics = Sensor->DescribeCamera();
        return Timing;
    };
    auto ExportingTick = [](UCameraSensorBase* Sensor)
    {
        Sensor->FOVAngle = 100.0f;
        FReadbackFrame Tick;
        Tick.Frame = 7;
        Tick.TimingInfo = MakeTiming(9, 9000000000);
        Tick.TimingInfo.CameraIntrinsics = Sensor->DescribeCamera();
        return Tick;
    };
    auto Check = [this, &Fake](const TCHAR* What, const FSensorTimingInfo& Landed, const FReadbackFrame& Tick, int32 WantImages)
    {
        TestTrue(FString::Printf(TEXT("[%s] precondition: the two cameras differ"), What),
            Landed.CameraIntrinsics->Fx != Tick.TimingInfo.CameraIntrinsics->Fx);
        int32 Images = 0;
        for (const FSensorOutputRecord& Record : Fake->Records)
        {
            const FString Name = Record.GetRelativeFilePath();
            TestEqual(FString::Printf(TEXT("[%s] %s: the LANDED frame's number"), What, *Name), Record.FrameNumber, static_cast<int64>(7));
            TestEqual(FString::Printf(TEXT("[%s] %s: the landed frame's capture start"), What, *Name), Record.CaptureStartNs, Landed.CaptureStartNs);
            TestEqual(FString::Printf(TEXT("[%s] %s: the landed frame's capture end"), What, *Name), Record.CaptureEndNs, Landed.CaptureEndNs);
            if (Record.Payload->GetKind() == ESensorRecordKind::LdrImage || Record.Payload->GetKind() == ESensorRecordKind::HdrImage)
            {
                ++Images;
                TestTrue(FString::Printf(TEXT("[%s] %s: the camera the frame was CAPTURED with"), What, *Name),
                    Record.CameraIntrinsics.IsSet() && Record.CameraIntrinsics->Fx == Landed.CameraIntrinsics->Fx);
            }
        }
        TestEqual(FString::Printf(TEXT("[%s] image records"), What), Images, WantImages);
        TestEqual(FString::Printf(TEXT("[%s] ...and the frame's metadata record"), What), Fake->Records.Num(), WantImages + 1);
    };

    // ---- depth ----
    {
        UTestPolledDepthSensor* Depth = NewObject<UTestPolledDepthSensor>(Fx.HostActor);
        Setup(Depth);
        Depth->Outputs = {
            FDepthSensorOutputConfig(true, TEXT("raw"), EDepthSensorOutputType::DepthRawEXR),
            FDepthSensorOutputConfig(true, TEXT("raw_norm16"), EDepthSensorOutputType::DepthNormalized16),
            FDepthSensorOutputConfig(true, TEXT("rgb"), EDepthSensorOutputType::RGB),
        };
        Depth->Landed.Frame = 7;
        Depth->Landed.Pixels.Init(FLinearColor(0.125f, 0.25f, 0.5f, 500.0f), W * H);
        Depth->Landed.Timing = LandedTiming(Depth);
        const FReadbackFrame Tick = ExportingTick(Depth);
        TestTrue(TEXT("[depth] the frame was gathered"), RealisticSensorsTests::ExportThroughFrameWorker(*Depth, Tick));
        Check(TEXT("depth"), Depth->Landed.Timing, Tick, 3);

        Fake->Records.Reset();
        FReadbackFrame NotLanded = Tick;
        NotLanded.Frame = 8;
        TestTrue(TEXT("[depth] a frame whose readback has not landed is gathered (it counts as exported)"),
            RealisticSensorsTests::ExportThroughFrameWorker(*Depth, NotLanded));
        TestEqual(TEXT("[depth] ...and emits nothing (never the tick's timing)"), Fake->Records.Num(), 0);
    }

    // ---- optical flow ----
    {
        Fake->Records.Reset();
        UTestPolledFlowSensor* Flow = NewObject<UTestPolledFlowSensor>(Fx.HostActor);
        Setup(Flow);
        Flow->Outputs = {
            FOpticalFlowOutputConfig(true, TEXT("raw"), EOpticalFlowOutputType::FlowRawEXR),
            FOpticalFlowOutputConfig(true, TEXT("raw_colorized"), EOpticalFlowOutputType::FlowColorized),
        };
        Flow->Landed.Frame = 7;
        Flow->Landed.Pixels.Init(FLinearColor(0.5f, 0.5f, 0.0f, 1.0f), W * H);   // encoded: at rest
        Flow->Landed.Timing = LandedTiming(Flow);
        const FReadbackFrame Tick = ExportingTick(Flow);
        TestTrue(TEXT("[flow] the frame was gathered"), RealisticSensorsTests::ExportThroughFrameWorker(*Flow, Tick));
        Check(TEXT("flow"), Flow->Landed.Timing, Tick, 2);

        Fake->Records.Reset();
        FReadbackFrame NotLanded = Tick;
        NotLanded.Frame = 8;
        TestTrue(TEXT("[flow] a frame whose readback has not landed is gathered (it counts as exported)"),
            RealisticSensorsTests::ExportThroughFrameWorker(*Flow, NotLanded));
        TestEqual(TEXT("[flow] ...and emits nothing"), Fake->Records.Num(), 0);
    }

    TestTrue(TEXT("the export queue is idle"), FSensorExportUtils::FlushPendingExports(10.0f));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// A sink list without "files" leaves nothing on disk to count, and a listed sink that is not
// registered counts nothing: "the sensor emitted" had no observable there at all. The session's
// end says it, per sensor and output family (the testbed's stages/scripts/verify_sink_routing.py reads
// the lines).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkEmittedCountsTest,
    "RealisticSensors.Sink.EmittedRecordsAreSaidAtSessionEnd",
    TestFlags)

bool FRSSinkEmittedCountsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Manual);
    const FString OutDir = SinkTestDir() / TEXT("EmittedCounts");
    Sensor->GetCommonSettings().OutputPath = OutDir;
    Sensor->GetCommonSettings().Sinks = {};   // nothing consumes: the count is of what was HANDED over
    AddExpectedMessagePlain(TEXT("lists no sinks"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);

    const FSensorSinkSession Session{ OutDir, FString(), /*SessionKey*/ 4001, /*OwnerKey*/ 41 };
    auto EmitFrame = [&](uint64 SessionKey, int64 Frame, const TCHAR* Channel)
    {
        FSensorOutputRecord Record = FSensorOutput::MakeFrameRecord(*Sensor, MakeTiming(Frame, 1000 + Frame), Channel, TEXT("txt"),
            FSensorPayload::MakeText(TEXT("x")));
        Record.SessionKey = SessionKey;
        FSensorOutput::Emit(*Sensor, Record);
    };
    auto EmitRows = [&](uint64 SessionKey, int32 N, bool bCloses)
    {
        FSensorRows Rows;
        Rows.Columns = { FSensorRowColumn::Integer(TEXT("n")) };
        for (int32 i = 0; i < N; ++i) { Rows.AddRow({ i }); }
        const FSensorTimingInfo Timing = MakeTiming(0, 1000);
        FSensorOutputRecord Record = FSensorOutput::MakeRowsRecord(*Sensor, N > 0 ? &Timing : nullptr,
            ESensorRowTable::ImuSamples, TEXT("imu_data"), MoveTemp(Rows));
        Record.bClosesTable = bCloses;
        Record.SessionKey = SessionKey;
        FSensorOutput::Emit(*Sensor, Record);
    };

    FSensorOutput::NotifySessionStarted({}, Sensor, Session);
    EmitFrame(Session.SessionKey, 0, TEXT("raw"));
    EmitFrame(Session.SessionKey, 1, TEXT("raw"));
    EmitFrame(Session.SessionKey, 1, TEXT("metadata"));
    EmitRows(Session.SessionKey, 0, false);    // opens the table: no row
    EmitRows(Session.SessionKey, 2, false);
    EmitRows(Session.SessionKey, 1, false);
    EmitRows(Session.SessionKey, 0, true);     // closes it: no row
    FSensorOutputRecord Sidecar = FSensorOutput::MakeSidecarRecord(*Sensor, TEXT("sensor_config"), TEXT("json"), FSensorPayload::MakeText(TEXT("{}")));
    Sidecar.SessionKey = Session.SessionKey;
    FSensorOutput::Emit(*Sensor, Sidecar);
    EmitFrame(0, 2, TEXT("raw"));              // outside any session: not this session's
    EmitFrame(4999, 2, TEXT("raw"));           // another session's

    TArray<FString> Lines;
    {
        FLogCapture Log;
        FSensorOutput::NotifySessionEnded({}, Sensor, Session);
        for (const FString& Line : Log.Lines)
        {
            if (Line.Contains(TEXT("emitted"))) { Lines.Add(Line); }
        }
    }
    const FString Want = FString::Printf(TEXT("SensorOutput: session at %s: '%s/%s' emitted 7 record(s) to its sink list: imu_data=3 metadata=1 raw=2 sensor_config=1"),
        *OutDir, *FRsNameRegistry::NameForLookup(Fx.HostActor), *Sensor->GetSensorName());
    if (TestEqual(TEXT("one line for the session's one sensor"), Lines.Num(), 1))
    {
        TestTrue(FString::Printf(TEXT("the line: families in name order, a table counted in ROWS (got: %s; want it to end: %s)"), *Lines[0], *Want),
            Lines[0].EndsWith(Want));
    }
    {
        FLogCapture Log;
        FSensorOutput::NotifySessionEnded({}, Sensor, Session);
        TestFalse(TEXT("said once: a second end says nothing"), Log.Lines.ContainsByPredicate([](const FString& L) { return L.Contains(TEXT("emitted")); }));
    }
    FSensorOutput::NotifySessionEnded({}, Sensor, FSensorSinkSession{ OutDir, FString(), 4999, 41 });   // tidy the other session's count
    return true;
}

// Asking where a file WOULD be is not a write. The path function made the channel's directory,
// so the `capture` RPC reply — which names each sensor's metadata file to say whether it is on
// disk — left an empty metadata/ folder for every sensor whose sink list has no "files".

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkPathCreatesNothingTest,
    "RealisticSensors.Sink.PathForAFileCreatesNothing",
    TestFlags)

bool FRSSinkPathCreatesNothingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FString OutDir = SinkTestDir() / TEXT("PathOnly");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Manual);
    Sensor->GetCommonSettings().OutputPath = OutDir;
    Sensor->GetCommonSettings().Sinks = { FName(RS::FileSinkName) };

    const FString Path = Sensor->GetExportPath(TEXT("metadata"), 3, TEXT("json"));
    TestTrue(TEXT("the path is the frame's file under the channel"), Path.EndsWith(TEXT("PathOnly/metadata/000003.json")));
    FSensorOutputRecord Record = FSensorOutput::MakeFrameRecord(*Sensor, MakeTiming(3, 3000), TEXT("metadata"), TEXT("json"),
        FSensorPayload::MakeText(TEXT("{}")));
    TestEqual(TEXT("the file sink names the same file for the record"), FFileSink::GetFilePath(Record), Path);
    TestFalse(TEXT("naming the file created no folder"), IFileManager::Get().DirectoryExists(*OutDir));

    // The write makes the folder.
    Record.bSynchronous = true;
    TestTrue(TEXT("the file sink took the record"), FSensorOutput::Emit(*Sensor, Record).WasAcceptedBy(FName(RS::FileSinkName)));
    TestTrue(TEXT("...and the write created the folder and the file"), FSensorExportUtils::FlushPendingExports(10.0f)
        && IFileManager::Get().FileSize(*Path) > 0);

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (c3e) A DVS frame: the source RGB and the event visualization are records
// ----------------------------------------------------------------------------
//
// The DVS reads no readback queue: its source RGB is written AT the capture, and its event
// visualization when the generator hands the frame's batch back — captures later when it reads
// back asynchronously. Both are image records now. What this pins beyond the other sensors:
//   - the visualization of a frame exported captures later carries the camera the frame was
//     CAPTURED with (the FOV is changed in between), and the frame's event window as its
//     capture time — start at the previous render, end at this one (ADR-0034);
//   - every SourceRGB output of a frame shares ONE payload: the tonemapped buffer is moved into
//     it, not copied per output;
//   - an event file is a data record (RS ADR-0040 step 4) whose payload is DEFERRED — the text
//     is produced when a reader first asks, so the file sink encodes it on its export thread —
//     and with a list that lacks "files" nothing of the frame is on disk.
// The generator is a fake with one capture of latency (no renderer under -nullrhi); the source
// RGB step is driven with hand-fed HDR pixels, since nothing can be read from a render target.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkDVSFrameRecordsTest,
    "RealisticSensors.Sink.RecordsFromDVSFrame",
    TestFlags)

bool FRSSinkDVSFrameRecordsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_dvs"));

    constexpr int32 W = 6, H = 4;
    UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor);
    Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    const FString OutDir = SinkTestDir() / TEXT("DVSFrame");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Dvs->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Dvs->ImageWidth = W;
    Dvs->ImageHeight = H;
    Dvs->FOVAngle = 65.0f;
    Dvs->bEnableVisualizationRT = false;
    Dvs->Config.bEnableDiagnosticLog = false;
    Dvs->Config.BackgroundColor = FLinearColor(0.0f, 0.0f, 0.0f, 1.0f);
    Dvs->Config.PositiveColor = FLinearColor(1.0f, 0.0f, 0.0f, 1.0f);
    Dvs->Config.NegativeColor = FLinearColor(0.0f, 0.0f, 1.0f, 1.0f);
    Dvs->Outputs = {
        FDVSOutputConfig(true, TEXT("raw_colorized"), EDVSOutputType::Visualization),
        FDVSOutputConfig(true, TEXT("rgb"), EDVSOutputType::SourceRGB, EImageExportFormat::JPG, 72),
        FDVSOutputConfig(true, TEXT("rgb_png"), EDVSOutputType::SourceRGB),
        FDVSOutputConfig(true, TEXT("raw"), EDVSOutputType::EventsCSV),
    };
    Fx.HostActor->AddInstanceComponent(Dvs);
    Dvs->RegisterComponent();

    // As InitializeSensor leaves the sensor, without rendering: a generator, a render target that
    // is handed to it and never read, and the visualization buffer OnRenderTargetCreated sizes.
    FSinkTestDvsGenerator* Generator = new FSinkTestDvsGenerator(W, H);
    Dvs->Generator = TUniquePtr<IDVSEventGenerator>(Generator);
    Dvs->RenderTarget = NewObject<UTextureRenderTarget2D>(Dvs);
    Dvs->PreviousRenderNs = INDEX_NONE;
    Dvs->VisualizationBufferNum = W * H;

    const FWantImage WantRgb[] = {
        { TEXT("rgb"),     TEXT("jpg"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8Color, EImageExportFormat::JPG, 72 },
        { TEXT("rgb_png"), TEXT("png"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8Color, EImageExportFormat::PNG, 90 },
    };
    const FWantImage WantVis[] = {
        { TEXT("raw_colorized"), TEXT("png"), ESensorRecordKind::LdrImage, ESensorPixelEncoding::Bgra8FalseColor, EImageExportFormat::PNG, 90 },
    };
    auto Stamped = [Dvs](int64 Frame, int64 EndNs)
    {
        // As the driver hands a DVS its capture: an instant (the DVS moves the start back itself),
        // stamped with the camera of the moment by PerformCapture.
        FSensorTimingInfo Timing;
        Timing.FrameNumber = Frame;
        Timing.CaptureStartNs = EndNs;
        Timing.CaptureEndNs = EndNs;
        Timing.CameraIntrinsics = Dvs->DescribeCamera();
        return Timing;
    };
    TArray<FLinearColor> Hdr;
    Hdr.Init(FLinearColor(0.2f, 0.4f, 0.6f, 1.0f), W * H);

    // ---- the capture's own records: the source RGB, at the capture ----
    // The driver hands the DVS an INSTANT (start == end). What the capture emits itself is
    // stamped with the frame's window — it starts at the previous render — like the frame's
    // metadata and visualization, which come back with the batch (ADR-0034 decision A).
    {
        Dvs->GetCommonSettings().Sinks = { Fake.Name };
        const FSensorTimingInfo Capture = Stamped(5, 5000000000);
        constexpr int64 WindowStartNs = 4500000000;
        // What the frame's capture copies first (PerformCapture: the base's copy; ProcessCapturedData: the DVS's).
        Dvs->GetFramePipelineForTest().RecordFrame(5);
        Dvs->RecordDvsFrameSettings(Capture);
        TArray<FLinearColor> Pixels = Hdr;   // the capture's read: the source RGB takes it
        Dvs->EmitCaptureOutputs(Capture, WindowStartNs, &Pixels);
        Dvs->GetFramePipelineForTest().FlushFrameWorker();      // its delivery (a capture later, or a flush point)

        FSensorTimingInfo Timing = Capture;
        Timing.CaptureStartNs = WindowStartNs;
        TestTrue(TEXT("precondition: the capture is an instant, the window is not"),
            Capture.CaptureStartNs == Capture.CaptureEndNs && Timing.CaptureStartNs < Timing.CaptureEndNs);
        CheckImageRecords(*this, TEXT("rgb, fake"), *Dvs, Fx.HostActor, Fake->Records, WantRgb, Timing, W, H, /*bExpectCamera*/ true);
        for (const FSensorOutputRecord& Record : Fake->Records)
        {
            TestTrue(FString::Printf(TEXT("[rgb, fake] %s carries the frame's WINDOW [previous render, this render], not the capture's instant"),
                *Record.GetRelativeFilePath()), Record.CaptureStartNs == WindowStartNs && Record.CaptureEndNs == Capture.CaptureEndNs);
        }
        TestFalse(TEXT("[rgb, fake] no file sink listed: no file names are kept for the frame's metadata"),
            Dvs->PendingSourceRGBFilePaths.Contains(5));
        if (Fake->Records.Num() == 2)
        {
            TestTrue(TEXT("[rgb, fake] the two SourceRGB outputs share ONE payload"),
                Fake->Records[0].Payload.Get() == Fake->Records[1].Payload.Get());
        }
        TestTrue(TEXT("[rgb, fake] the export queue is idle"), FSensorExportUtils::FlushPendingExports(10.0f));
        const TArray<FString> OnDisk = FilesUnder(OutDir);
        TestEqual(FString::Printf(TEXT("[rgb, fake] a list without \"files\" writes NO source RGB (found: %s)"),
            *FString::Join(OnDisk, TEXT(", "))), OnDisk.Num(), 0);
        Fake->Records.Reset();
    }

    // ---- the visualization, when the batch comes back ----
    // Frame 0 is captured at FOV 65; the FOV changes; frame 1's capture hands frame 0's batch back.
    const FSensorTimingInfo Capture0 = Stamped(0, 1000000000);
    Dvs->GetFramePipelineForTest().RecordFrame(0);   // what PerformCapture records before it
    Dvs->ProcessCapturedData(Capture0);
    Dvs->GetFramePipelineForTest().FlushFrameWorker();       // the delivery of what it handed to the frame worker (nothing yet)
    TestEqual(TEXT("[vis] frame 0 is still in the generator: nothing emitted yet"), Fake->Records.Num(), 0);

    Dvs->FOVAngle = 100.0f;
    const FSensorTimingInfo Capture1 = Stamped(1, 1500000000);
    TestTrue(TEXT("precondition: the two captures have different cameras"),
        Capture0.CameraIntrinsics->Fx != Capture1.CameraIntrinsics->Fx);
    Dvs->GetFramePipelineForTest().RecordFrame(1);
    Dvs->ProcessCapturedData(Capture1);
    Dvs->GetFramePipelineForTest().FlushFrameWorker();       // the delivery of frame 0's batch
    {
        // Frame 0: the session's first window is [this, this], with no events.
        FSensorTimingInfo Frame0 = Capture0;
        const TArray<FSensorOutputRecord> Images = ImagesOf(Fake->Records);
        CheckImageRecords(*this, TEXT("vis, frame 0"), *Dvs, Fx.HostActor, Images, WantVis, Frame0, W, H, /*bExpectCamera*/ true);
        if (Images.Num() == 1)
        {
            const TArray<FColor>& Px = Images[0].Payload->GetLdr();
            TestTrue(TEXT("[vis, frame 0] no events: every pixel is the background"),
                !Px.ContainsByPredicate([](const FColor& C) { return C != FColor(0, 0, 0, 255); }));
        }
        Fake->Records.Reset();
    }

    // Frame 1 comes back at the session-end flush: its window starts at frame 0's render.
    Dvs->ExportFlushedBatches(/*bAtSessionEnd*/ false);
    Dvs->GetFramePipelineForTest().FlushFrameWorker();
    {
        FSensorTimingInfo Frame1 = Capture1;
        Frame1.CaptureStartNs = Capture0.CaptureEndNs;
        const TArray<FSensorOutputRecord> Images = ImagesOf(Fake->Records);
        CheckImageRecords(*this, TEXT("vis, frame 1"), *Dvs, Fx.HostActor, Images, WantVis, Frame1, W, H, /*bExpectCamera*/ true);
        if (Images.Num() == 1)
        {
            const TArray<FColor>& Px = Images[0].Payload->GetLdr();
            TestTrue(TEXT("[vis, frame 1] the positive event at (1, 1), the negative at (2, 3), background elsewhere"),
                Px[1 * W + 1] == FColor(255, 0, 0, 255) && Px[3 * W + 2] == FColor(0, 0, 255, 255) && Px[0] == FColor(0, 0, 0, 255));
        }
        // The frame's events: one data record, its text produced on first read (here).
        const FSensorOutputRecord* Events = FindChannel(Fake->Records, TEXT("raw"));
        if (TestNotNull(TEXT("[events, frame 1] the event CSV is a record"), Events))
        {
            const FWantData WantCsv = { TEXT("raw"), TEXT("csv"), ESensorRecordKind::Text, ESensorDataEncoding::DvsEventsCsv, false };
            CheckDataRecord(*this, TEXT("events, frame 1"), *Dvs, Fx.HostActor, *Events, WantCsv, Frame1);
            TestTrue(TEXT("[events, frame 1] its payload is deferred: nothing was encoded at the emit"), Events->Payload->IsDeferred());
            if (Events->GetKind() == ESensorRecordKind::Text)
            {
                TestEqual(TEXT("[events, frame 1] the text: header, then x,y,t,p per event"), Events->Payload->GetText(),
                    FString(TEXT("x,y,t,p\n1,1,1000000001,1\n2,3,1000000002,0\n")));
            }
        }
        TestTrue(TEXT("[vis] the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        const TArray<FString> OnDisk = FilesUnder(OutDir);
        TestEqual(FString::Printf(TEXT("[vis, fake] a list without \"files\" writes NO event file either (found: %s)"),
            *FString::Join(OnDisk, TEXT(", "))), OnDisk.Num(), 0);
        Fake->Records.Reset();
    }

    // ---- fake + files: the frame's files, in the order its metadata names them ----
    {
        IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
        Dvs->GetCommonSettings().Sinks = { Fake.Name, FName(RS::FileSinkName) };
        const FSensorTimingInfo Capture2 = Stamped(2, 2000000000);
        // What ProcessCapturedData does with the source RGB it exported at the capture: under
        // -nullrhi its own readback of the render target yields nothing.
        Dvs->GetFramePipelineForTest().RecordFrame(2);
        Dvs->RecordDvsFrameSettings(Capture2);
        TArray<FLinearColor> Pixels = Hdr;
        Dvs->EmitCaptureOutputs(Capture2, Dvs->PreviousRenderNs, &Pixels);
        Dvs->ProcessCapturedData(Capture2);
        Dvs->ExportFlushedBatches(/*bAtSessionEnd*/ false);
        Dvs->GetFramePipelineForTest().FlushFrameWorker();

        TestEqual(TEXT("[fake+files] three image records: two source RGB, one visualization"), ImagesOf(Fake->Records).Num(), 3);
        const FSensorOutputRecord* Meta = FindChannel(Fake->Records, *Dvs->GetCommonSettings().MetadataSubfolder);
        TSharedPtr<FJsonObject> Root;
        const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
        if (TestTrue(TEXT("[fake+files] the frame's metadata record lists its files"), Meta
                && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Meta->Payload->GetText()), Root) && Root.IsValid()
                && Root->TryGetArrayField(TEXT("output_files"), Files)))
        {
            TArray<FString> Listed;
            for (const TSharedPtr<FJsonValue>& V : *Files) { Listed.Add(V->AsString()); }
            const TArray<FString> WantFiles = { TEXT("rgb/000002.jpg"), TEXT("rgb_png/000002.png"),
                TEXT("raw_colorized/000002.png"), TEXT("raw/000002.csv") };
            TestTrue(FString::Printf(TEXT("[fake+files] output_files: source RGB, then the outputs in order, relative (got: %s)"),
                *FString::Join(Listed, TEXT(", "))), Listed == WantFiles);
            TestTrue(TEXT("[fake+files] the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
            for (const FString& Rel : WantFiles)
            {
                TestTrue(FString::Printf(TEXT("[fake+files] %s is on disk"), *Rel), IFileManager::Get().FileSize(*(OutDir / Rel)) > 0);
            }
        }
    }

    Dvs->Generator.Reset();
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (c4) Every camera image record carries the camera its sensor_config states
// ----------------------------------------------------------------------------
//
// A sink that needs the camera model (the ROS sink's camera_info) reads it from the record
// (FSensorOutputRecord::CameraIntrinsics), not from the text of a sensor_config it may never have
// been sent. The images are emitted FIRST here, with no config record before them; the config
// each sensor then writes must state the same projection, raster and pinhole, number for number.
// The record's camera is the one its frame's timing carries — stamped at capture by
// UCameraSensorBase::PerformCapture, here by Stamped() since no renderer captures in this test.
// The RGB case is also pinned to numbers computed by hand, so the comparison with the config
// (the same function's other output) is not the only thing holding the pinhole.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkImageRecordsCarryIntrinsicsTest,
    "RealisticSensors.Sink.ImageRecordsCarryIntrinsics",
    TestFlags)

bool FRSSinkImageRecordsCarryIntrinsicsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_intrinsics"));

    // Odd, non-square rasters and FOVs that differ per sensor: a swapped width/height, a shared
    // constant or another sensor's numbers shows.
    auto Prepare = [&](UCameraSensorBase* Cam, int32 W, int32 H, float Fov, const TCHAR* Leaf)
    {
        Cam->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Cam->GetCommonSettings().Sinks = { Fake.Name };
        Cam->GetCommonSettings().OutputPath = SinkTestDir() / Leaf;   // absolute; never written
        Cam->ImageWidth = W;
        Cam->ImageHeight = H;
        Cam->FOVAngle = Fov;
        Fx.HostActor->AddInstanceComponent(Cam);
        Cam->RegisterComponent();
    };

    // A frame's timing as PerformCapture leaves it: the camera snapshotted beside the pose.
    auto Stamped = [](const UCameraSensorBase* Cam, int64 Frame, int64 EndNs)
    {
        FSensorTimingInfo Timing = MakeTiming(Frame, EndNs);
        Timing.CameraIntrinsics = Cam->DescribeCamera();
        return Timing;
    };

    // After the sensor emitted its images: every image record carries the camera, and the
    // sensor_config the sensor writes NEXT states the same one.
    auto Check = [&](const TCHAR* Label, UCameraSensorBase* Cam, int32 W, int32 H, bool bExpectPinhole)
    {
        int32 Images = 0;
        TArray<FSensorCameraIntrinsics> Carried;
        for (const FSensorOutputRecord& R : Fake->Records)
        {
            if (R.GetKind() != ESensorRecordKind::LdrImage && R.GetKind() != ESensorRecordKind::HdrImage)
            {
                TestFalse(FString::Printf(TEXT("[%s] %s: a record that is not an image carries no camera"), Label,
                    *R.GetRelativeFilePath()), R.CameraIntrinsics.IsSet());
                continue;
            }
            ++Images;
            if (TestTrue(FString::Printf(TEXT("[%s] %s: the image record carries its camera"), Label, *R.Channel),
                    R.CameraIntrinsics.IsSet()))
            {
                Carried.Add(R.CameraIntrinsics.GetValue());
            }
        }
        if (!TestTrue(FString::Printf(TEXT("[%s] the sensor emitted image records"), Label), Images > 0)
            || Carried.Num() != Images)
        {
            return;
        }

        Fake->Records.Reset();
        Cam->ExportConfigMetadata();
        const FSensorOutputRecord* Config = Fake->Records.FindByPredicate(
            [](const FSensorOutputRecord& R) { return R.FileStem == TEXT("sensor_config"); });
        TSharedPtr<FJsonObject> Root;
        if (!TestTrue(FString::Printf(TEXT("[%s] the sensor_config record parses"), Label), Config
                && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Config->Payload->GetText()), Root) && Root.IsValid()))
        {
            return;
        }
        TestFalse(FString::Printf(TEXT("[%s] the config record itself carries no camera"), Label), Config->CameraIntrinsics.IsSet());

        const TSharedPtr<FJsonObject>* Resolution = nullptr;
        const TSharedPtr<FJsonObject>* Intrinsics = nullptr;
        const bool bHasPinhole = Root->TryGetObjectField(TEXT("intrinsics"), Intrinsics);
        if (!TestTrue(FString::Printf(TEXT("[%s] the config has a resolution"), Label),
                Root->TryGetObjectField(TEXT("resolution"), Resolution)))
        {
            return;
        }
        TestEqual(FString::Printf(TEXT("[%s] the config states a pinhole exactly for a perspective camera"), Label),
            bHasPinhole, bExpectPinhole);
        TestEqual(FString::Printf(TEXT("[%s] the config's raster is the one configured: width"), Label),
            static_cast<int32>((*Resolution)->GetNumberField(TEXT("width"))), W);
        TestEqual(FString::Printf(TEXT("[%s] ...height"), Label),
            static_cast<int32>((*Resolution)->GetNumberField(TEXT("height"))), H);

        for (const FSensorCameraIntrinsics& C : Carried)
        {
            TestEqual(FString::Printf(TEXT("[%s] projection, as the config spells it"), Label),
                FString(GetCameraProjectionName(C.Projection)), Root->GetStringField(TEXT("projection")));
            TestEqual(FString::Printf(TEXT("[%s] image width"), Label),
                static_cast<double>(C.ImageWidth), (*Resolution)->GetNumberField(TEXT("width")));
            TestEqual(FString::Printf(TEXT("[%s] image height"), Label),
                static_cast<double>(C.ImageHeight), (*Resolution)->GetNumberField(TEXT("height")));
            TestEqual(FString::Printf(TEXT("[%s] IsPinhole"), Label), C.IsPinhole(), bExpectPinhole);
            if (bHasPinhole)
            {
                // Exact: the config's number is the record's double, written and read back.
                TestTrue(FString::Printf(TEXT("[%s] fx, fy, cx, cy equal the config's (record %.17g %.17g %.17g %.17g)"),
                        Label, C.Fx, C.Fy, C.Cx, C.Cy),
                    C.Fx == (*Intrinsics)->GetNumberField(TEXT("fx")) && C.Fy == (*Intrinsics)->GetNumberField(TEXT("fy"))
                    && C.Cx == (*Intrinsics)->GetNumberField(TEXT("cx")) && C.Cy == (*Intrinsics)->GetNumberField(TEXT("cy")));
                TestTrue(FString::Printf(TEXT("[%s] the pinhole is a real one (fx %.17g)"), Label, C.Fx), C.Fx > 0.0 && C.Fy > 0.0);
            }
            else
            {
                // As the config's "intrinsics": null — the pinhole numbers stay unset.
                TestTrue(FString::Printf(TEXT("[%s] an orthographic camera carries no pinhole numbers"), Label),
                    C.Fx == 0.0 && C.Fy == 0.0 && C.Cx == 0.0 && C.Cy == 0.0);
            }
        }
        Fake->Records.Reset();
    };

    // ---- thermal: an EXR (HDR) and a colorized PNG (LDR) channel ----
    {
        constexpr int32 W = 9, H = 5;
        AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
        UTestQueuedThermalSensor* Thermal = NewObject<UTestQueuedThermalSensor>(Fx.HostActor);
        Prepare(Thermal, W, H, 70.0f, TEXT("IntrinsicsThermal"));
        Thermal->GetCommonSettings().bExportFrameMetadata = false;   // the image records alone
        Thermal->Config.SourceMode = EThermalSourceMode::Material;
        Thermal->Config.bExportAllDebugChannels = false;
        TArray<FLinearColor> Pixels;
        Pixels.Init(RealisticSensorsTests::ThermalSurfacePixel(21.5f), W * H);
        const auto Deliver = [&](const FSensorTimingInfo& Timing)   // as a gather and a delivery hand it over
        {
            RealisticSensorsTests::DeliverThermalFrame(*Thermal, RealisticSensorsTests::MakeThermalFrame(*Thermal, Timing, Pixels, W, H));
        };
        FThermalOutputConfig Raw(true, TEXT("raw"), EThermalOutputType::TemperatureRawEXR);
        Raw.DebugChannel = EThermalDebugChannel::ApparentTemperature;
        FThermalOutputConfig Colorized(true, TEXT("raw_colorized"), EThermalOutputType::Colorized);
        Colorized.DebugChannel = EThermalDebugChannel::ApparentTemperature;
        Thermal->Outputs = { Raw, Colorized };

        Fake->Records.Reset();
        Deliver(Stamped(Thermal, 1, 1000));
        TestEqual(TEXT("[thermal] two image records"), Fake->Records.Num(), 2);
        Check(TEXT("thermal"), Thermal, W, H, /*bExpectPinhole*/ true);

        // The same sensor turned orthographic (S12's top-down thermal): the projection kind
        // changes and the pinhole goes, on the record as in the config.
        Thermal->ProjectionType = ECameraProjectionMode::Orthographic;
        Thermal->OrthoWidth = 450.0f;
        Deliver(Stamped(Thermal, 2, 2000));
        Check(TEXT("thermal, orthographic"), Thermal, W, H, /*bExpectPinhole*/ false);

        // A timing no capture stamped (a caller that emits by hand): the image, and no camera —
        // never the sensor's camera of the moment passed off as the frame's.
        Deliver(MakeTiming(3, 3000));
        TestEqual(TEXT("[thermal, unstamped timing] the images still go out"), Fake->Records.Num(), 2);
        for (const FSensorOutputRecord& R : Fake->Records)
        {
            TestFalse(FString::Printf(TEXT("[thermal, unstamped timing] %s carries no camera"), *R.Channel), R.CameraIntrinsics.IsSet());
            TestTrue(FString::Printf(TEXT("[thermal, unstamped timing] %s: the sensor's raster"), *R.Channel), R.Width == W && R.Height == H);
        }
        Fake->Records.Reset();
    }

    // ---- RGB: the hand-computed case ----
    {
        // 64 x 48 at a 60 degree horizontal FOV:
        //   fx = (W / 2) / tan(FOV / 2) = 32 / tan(30 deg) = 32 * sqrt(3) = 55.42562584...
        //   fy = fx (square pixels), cx = W / 2 = 32, cy = H / 2 = 24.
        constexpr int32 W = 64, H = 48;
        USceneCaptureSensor* Rgb = NewObject<USceneCaptureSensor>(Fx.HostActor);
        Prepare(Rgb, W, H, 60.0f, TEXT("IntrinsicsRgb"));
        Rgb->GetCommonSettings().bExportFrameMetadata = false;   // the image record alone
        USceneCaptureSensor::FRgbFrameInput In;   // the frame's computing over made-up pixels, as a gather hands it over
        In.Timing = Stamped(Rgb, 1, 1000);
        In.Outputs = Rgb->Outputs;
        In.Raster = Rgb->GetFrameRaster(In.Timing);   // stamped: its capture's camera
        In.bIsHDR = false;
        TArray<FColor> Pixels;
        Pixels.Init(FColor(10, 20, 30, 0), W * H);
        In.Pixels = RealisticSensorsTests::MakeLdrReadbackFrame(Pixels, W, H);
        Fake->Records.Reset();
        RealisticSensorsTests::DeliverAsCapturedFrame(*Rgb, 1, USceneCaptureSensor::ComputeFrame(MoveTemp(In)));
        if (TestEqual(TEXT("[rgb] one image record"), Fake->Records.Num(), 1) && Fake->Records[0].CameraIntrinsics.IsSet())
        {
            const FSensorOutputRecord& R = Fake->Records[0];
            const FSensorCameraIntrinsics& C = R.CameraIntrinsics.GetValue();
            TestTrue(TEXT("[rgb] perspective"), C.Projection == ESensorCameraProjection::Perspective && C.IsPinhole());
            TestEqual(TEXT("[rgb] image width 64"), C.ImageWidth, 64);
            TestEqual(TEXT("[rgb] image height 48"), C.ImageHeight, 48);
            TestEqual(TEXT("[rgb] the record's raster is the camera's: width"), R.Width, C.ImageWidth);
            TestEqual(TEXT("[rgb] ...height"), R.Height, C.ImageHeight);
            TestEqual(TEXT("[rgb] fx = 32 / tan(30 deg) = 55.4256258"), C.Fx, 55.4256258, 1e-4);
            TestEqual(TEXT("[rgb] fy = fx"), C.Fy, 55.4256258, 1e-4);
            TestEqual(TEXT("[rgb] cx = 32"), C.Cx, 32.0, 1e-9);
            TestEqual(TEXT("[rgb] cy = 24"), C.Cy, 24.0, 1e-9);
        }
        Check(TEXT("rgb"), Rgb, W, H, /*bExpectPinhole*/ true);
    }

    // ---- segmentation: class, colorized and instance channels ----
    {
        constexpr int32 W = 11, H = 6;
        USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
        Seg->Config.bEnableInstanceOutput = true;
        Prepare(Seg, W, H, 100.0f, TEXT("IntrinsicsSeg"));
        static_cast<ISensorInterface*>(Seg)->InitializeSensor();   // an instance reader: drawn once, an instance image
        Seg->GetCommonSettings().bExportFrameMetadata = false;   // the image records alone
        Fake->Records.Reset();
        TArray<FLinearColor> ClassPass;
        ClassPass.Init(FLinearColor(7.0f / 255.0f, 0.0f, 0.0f, 1.0f), W * H);
        const FSensorTimingInfo Timing = Stamped(Seg, 1, 1000);
        Seg->GetFramePipelineForTest().RecordFrame(1);   // what the frame's capture records
        FSensorFrameOutput Output;
        if (TestTrue(TEXT("[seg] the frame was computed"),
            Seg->ComputeCapturedFrameForTest(1, Timing, RealisticSensorsTests::MakeHdr16ReadbackFrame(ClassPass, W, H), Output)))
        {
            Seg->GetFramePipelineForTest().DeliverCapturedFrameForTest(1, MoveTemp(Output));
        }
        TestEqual(TEXT("[seg] three image records"), Fake->Records.Num(), 3);
        Check(TEXT("seg"), Seg, W, H, /*bExpectPinhole*/ true);
        static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    }
    return true;
}

// ----------------------------------------------------------------------------
// (c5) The record's camera is the one its frame was CAPTURED with
// ----------------------------------------------------------------------------
//
// A frame is exported ticks after its capture (readback latency), and configure_sensor is not
// gated while a session runs: built from the sensor's members at export, the frames still in
// readback when the FOV changed went out with the NEW pinhole. The camera is snapshotted at
// capture, beside the pose, and travels with the frame. The readback is driven by hand here
// (UTestCameraSensor's fake queue: a frame lands when the test says so).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSCameraRecordCaptureTimeIntrinsicsTest,
    "RealisticSensors.CameraSensor.RecordCarriesCaptureTimeIntrinsics",
    TestFlags)

bool FRSCameraRecordCaptureTimeIntrinsicsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_capture_intrinsics"));

    UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor);
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S->GetCommonSettings().Sinks = { Fake.Name };
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->GetCommonSettings().OutputPath = SinkTestDir() / TEXT("CaptureIntrinsics");   // absolute; never written
    S->ImageWidth = 64;
    S->ImageHeight = 48;
    S->FOVAngle = 60.0f;            // fx = 32 / tan(30 deg) = 55.4256258
    S->bEmitImageOnExport = true;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    S->InitializeSensor();
    if (!S->IsInitialized())
    {
        AddError(TEXT("the test camera sensor did not initialize under this RHI"));
        return false;
    }
    Fake->Records.Reset();

    auto ImageOfFrame = [&](int64 Frame) -> const FSensorOutputRecord*
    {
        return Fake->Records.FindByPredicate([Frame](const FSensorOutputRecord& R)
            { return R.FrameNumber == Frame && R.GetKind() == ESensorRecordKind::LdrImage; });
    };

    // Frame 0 is captured at 60 degrees and stays in readback.
    S->PerformCapture(MakeTiming(0, 1000));
    TestNull(TEXT("frame 0 is in flight: nothing exported yet"), ImageOfFrame(0));

    // The camera is reconfigured while frame 0 is still in flight: 90 degrees (fx = 32 / tan(45 deg) = 32).
    S->FOVAngle = 90.0f;
    S->FakeQueue.Entries[0].bComplete = true;   // frame 0 lands
    S->PerformCapture(MakeTiming(1, 2000));     // captures frame 1 at 90 degrees, exports frame 0
    S->GetFramePipelineForTest().FlushFrameWorker();   // delivered now, as the next capture would

    const FSensorOutputRecord* Zero = ImageOfFrame(0);
    if (TestNotNull(TEXT("frame 0 was exported after the change"), Zero)
        && TestTrue(TEXT("frame 0's record carries a camera"), Zero->CameraIntrinsics.IsSet()))
    {
        TestEqual(TEXT("frame 0 carries the 60 degree pinhole it was CAPTURED with, not the 90 degree one set since"),
            Zero->CameraIntrinsics->Fx, 55.4256258, 1e-4);
        TestTrue(TEXT("...a perspective one"), Zero->CameraIntrinsics->IsPinhole());
    }

    // The projection changes while frame 1 is in flight: frame 1 was captured perspective at 90.
    S->ProjectionType = ECameraProjectionMode::Orthographic;
    S->FakeQueue.Entries.Last().bComplete = true;   // frame 1 lands
    S->PerformCapture(MakeTiming(2, 3000));         // captures frame 2 orthographic, exports frame 1
    S->GetFramePipelineForTest().FlushFrameWorker();

    const FSensorOutputRecord* One = ImageOfFrame(1);
    if (TestNotNull(TEXT("frame 1 was exported after the projection change"), One)
        && TestTrue(TEXT("frame 1's record carries a camera"), One->CameraIntrinsics.IsSet()))
    {
        TestTrue(TEXT("frame 1 is still the perspective camera it was captured with"), One->CameraIntrinsics->IsPinhole());
        TestEqual(TEXT("...at 90 degrees: fx = 32"), One->CameraIntrinsics->Fx, 32.0, 1e-4);
    }

    // ...and frame 2, captured after it, is orthographic.
    S->FakeQueue.Entries.Last().bComplete = true;   // frame 2 lands
    S->PerformCapture(MakeTiming(3, 4000));
    S->GetFramePipelineForTest().FlushFrameWorker();
    const FSensorOutputRecord* Two = ImageOfFrame(2);
    TestTrue(TEXT("frame 2, captured orthographic, says so"), Two && Two->CameraIntrinsics.IsSet()
        && Two->CameraIntrinsics->Projection == ESensorCameraProjection::Orthographic && !Two->CameraIntrinsics->IsPinhole());
    return true;
}

// ----------------------------------------------------------------------------
// (c) A world session's own records: FrameCosts + TrackedActors, one stamp per frame
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkSessionRecordsTest,
    "RealisticSensors.Sink.SessionRecords",
    TestFlags)

bool FRSSinkSessionRecordsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem missing on the transient test world."));
        return false;
    }
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_session"));
    WS->Sinks = { Fake.Name };

    AStaticMeshActor* Tracked = Fx.World->SpawnActor<AStaticMeshActor>();
    Tracked->Tags.Add(FName(TEXT("RS_Track")));

    constexpr float Step = 0.125f;
    if (!WS->StartRecording(ERSRecordingMode::FixedTimestep, Step, TEXT("SinkSessionRecords"), TEXT("RealisticSensorsTests")))
    {
        AddError(TEXT("StartRecording refused"));
        return false;
    }
    const FString SessionRoot = WS->GetCurrentSession().OutputPath;
    for (int32 i = 0; i < 3; ++i)
    {
        RealisticSensorsTests::TickWorld(Fx.World, Step);
    }
    WS->StopRecording();

    TestEqual(TEXT("the session's sink was told it started, once"), Fake->Started.Num(), 1);
    TestEqual(TEXT("...and ended, once"), Fake->Ended.Num(), 1);
    if (Fake->Started.Num() == 1)
    {
        TestEqual(TEXT("session start carries the session root"), Fake->Started[0].OutputRoot, SessionRoot);
        TestEqual(TEXT("session start carries the session id"), Fake->Started[0].SessionId, WS->GetCurrentSession().SessionId);
    }

    TMap<int64, TArray<const FSensorOutputRecord*>> ByFrame;
    for (const FSensorOutputRecord& R : Fake->Records)
    {
        ByFrame.FindOrAdd(R.FrameNumber).Add(&R);
    }
    TestTrue(FString::Printf(TEXT("three ticks produced three frames (got %d)"), ByFrame.Num()), ByFrame.Num() == 3);

    // NOTE: no cross-frame ordering here: the golden-output test asserts starts strictly increase in a
    // real run, and RealisticSensors.CaptureTime.* owns the capture-time rules.
    TArray<int64> Frames;
    ByFrame.GenerateKeyArray(Frames);
    Frames.Sort();
    TestTrue(TEXT("the frames are 0, 1, 2"), Frames == TArray<int64>{ 0, 1, 2 });
    for (const int64 Frame : Frames)
    {
        const TArray<const FSensorOutputRecord*>& Records = ByFrame[Frame];
        TSet<FString> Channels;
        for (const FSensorOutputRecord* R : Records)
        {
            Channels.Add(R->Channel);
            TestEqual(FString::Printf(TEXT("frame %lld %s: one capture start per frame"), Frame, *R->Channel),
                R->CaptureStartNs, Records[0]->CaptureStartNs);
            TestEqual(FString::Printf(TEXT("frame %lld %s: an instant: end == start"), Frame, *R->Channel),
                R->CaptureEndNs, R->CaptureStartNs);
            TestEqual(FString::Printf(TEXT("frame %lld %s: rooted at the session"), Frame, *R->Channel),
                R->ExportBasePath, SessionRoot);
            TestEqual(FString::Printf(TEXT("frame %lld %s: synchronous iff FrameCosts"), Frame, *R->Channel),
                R->bSynchronous, R->Channel == TEXT("FrameCosts"));
        }
        TestTrue(FString::Printf(TEXT("frame %lld: exactly FrameCosts + TrackedActors"), Frame),
            Records.Num() == 2 && Channels.Contains(TEXT("FrameCosts")) && Channels.Contains(TEXT("TrackedActors")));
    }

    TestFalse(TEXT("with only the fake listed, nothing reached disk"),
        FPaths::DirectoryExists(SessionRoot / TEXT("FrameCosts")) || FPaths::DirectoryExists(SessionRoot / TEXT("TrackedActors")));
    IFileManager::Get().DeleteDirectory(*SessionRoot, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// (d) An unknown sink name: Error once, skipped, the others still receive
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkUnknownNameTest,
    "RealisticSensors.Sink.UnknownSinkName",
    TestFlags)

bool FRSSinkUnknownNameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> A(TEXT("rs_test_unknown_a"));
    TScopedSink<FRecordingSink> Refuser(TEXT("rs_test_unknown_refuser"));
    Refuser->bAccept = false;

    // Unique per run: the Error is once per PROCESS per name, so a fixed name would be silent
    // on a second run of this test in one editor session.
    const FString MissingName = FString::Printf(TEXT("rs_test_no_such_sink_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FName Missing(*MissingName);
    UTestSensor* Sensor = Fx.SpawnSensorOnHost(ESensorControlMode::Manual);
    Sensor->GetCommonSettings().Sinks = { Missing, A.Name, Refuser.Name };

    AddExpectedErrorPlain(FString::Printf(TEXT("no sink is registered as '%s'"), *MissingName),
        EAutomationExpectedErrorFlags::Contains, 1);

    FSensorEmitResult Result;
    for (int32 i = 0; i < 3; ++i)
    {
        Result = FSensorOutput::Emit(*Sensor, TextRecord(*Sensor, TEXT("x")));
    }
    TestEqual(TEXT("the known sink listed AFTER the unknown one still got every record"), A->Records.Num(), 3);
    TestEqual(TEXT("so did the refusing one"), Refuser->Records.Num(), 3);
    TestTrue(TEXT("accepted: A only"), Result.Accepted.Num() == 1 && Result.WasAcceptedBy(A.Name));
    TestTrue(TEXT("refused: the refuser only — the unknown name is a config error, not a refusal"),
        Result.Refused.Num() == 1 && Result.Refused[0] == Refuser.Name && !Result.AllAccepted());
    return true;
}

// ----------------------------------------------------------------------------
// (e) Two queued writes to ONE path land in submission order
// ----------------------------------------------------------------------------
//
// A large write followed by a small one to the same file. Run as independent thread-pool
// tasks, the small one finishes first (or fails on the large one's file handle) and the
// large one lands LAST — the file then holds the older content. Measured on
// instance_map.json, 2026-09-24. Red against the pre-seam export path, 3 of 3 rounds (the
// small write failed on the large one's handle every time). Three rounds, fresh path each.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkSamePathOrderTest,
    "RealisticSensors.Sink.FileSink.SamePathWritesLandInSubmissionOrder",
    TestFlags)

bool FRSSinkSamePathOrderTest::RunTest(const FString& Parameters)
{
    const FString Dir = SinkTestDir() / TEXT("Order");
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);

    // ~24 MB: long enough to encode and write that a later small write overtakes it
    // whenever the two run concurrently.
    const FString Large = FString::ChrN(24 * 1024 * 1024, TEXT('A'));

    for (int32 Round = 0; Round < 3; ++Round)
    {
        const FString Path = Dir / FString::Printf(TEXT("round_%d.txt"), Round);
        const FString Last = FString::Printf(TEXT("last write, round %d"), Round);

        TestTrue(TEXT("the large write was queued"), FRSFileWriterTestAccess::QueueText(CopyTemp(Large), Path));
        TestTrue(TEXT("the small write was queued"), FRSFileWriterTestAccess::QueueText(CopyTemp(Last), Path));
        TestTrue(TEXT("the queue drained"), FSensorExportUtils::FlushPendingExports(30.0f));

        FString OnDisk;
        FFileHelper::LoadFileToString(OnDisk, *Path);
        // Compared by value, reported by length and head: a failure must not log 24 MB.
        TestTrue(FString::Printf(TEXT("round %d: the file holds the LAST submitted content "
                                      "(got %d chars starting \"%s\")"),
            Round, OnDisk.Len(), *OnDisk.Left(24)), OnDisk == Last);
    }

    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// A synchronous record keeps its file's submission order, both ways round
// ----------------------------------------------------------------------------
//
// (1) Queued -> synchronous: the lane has a write pending; the synchronous one runs behind it
//     on the drainer and has landed when Consume returns.
// (2) Synchronous -> queued (the hand-off): the synchronous write OWNS a free lane when an
//     async write of the same file arrives; the async one queues, and lands after it. Made
//     deterministic by submitting the async write from inside the synchronous write's callback.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkSynchronousAfterQueuedTest,
    "RealisticSensors.Sink.FileSink.SynchronousWriteLandsAfterQueuedWrites",
    TestFlags)

bool FRSSinkSynchronousAfterQueuedTest::RunTest(const FString& Parameters)
{
    const FString Dir = SinkTestDir() / TEXT("Sync");
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);

    // (1) queued, then synchronous
    {
        FFileSink FileSink;
        FSensorOutputRecord Record;
        Record.ExportBasePath = Dir;
        Record.FileStem = TEXT("sidecar");
        Record.Extension = TEXT("json");
        const FString Path = FFileSink::GetFilePath(Record);
        TestEqual(TEXT("a sidecar's file is <base>/<stem>.<ext>"), Path, FPaths::Combine(Dir, TEXT("sidecar.json")));

        TestTrue(TEXT("(1) the large async write was queued"),
            FRSFileWriterTestAccess::QueueText(FString::ChrN(24 * 1024 * 1024, TEXT('A')), Path));

        Record.Payload = FSensorPayload::MakeText(FString(TEXT("{\"synchronous\": true}")));
        Record.bSynchronous = true;
        TestTrue(TEXT("(1) the synchronous write reports it landed"), FileSink.Consume(Record));

        // No flush: a synchronous record is on disk when Consume returns — and the queued
        // write before it has landed too, or it would overwrite this one later.
        FString OnDisk;
        FFileHelper::LoadFileToString(OnDisk, *Path);
        TestTrue(FString::Printf(TEXT("(1) the file holds the synchronous content (got %d chars)"), OnDisk.Len()),
            OnDisk == TEXT("{\"synchronous\": true}"));
        TestEqual(TEXT("(1) nothing was left queued for that file"), FSensorExportUtils::GetPendingCount(), 0);
    }

    // (2) synchronous owns the lane, an async write arrives meanwhile
    {
        const FString Path = Dir / TEXT("handoff.txt");
        const FString SyncText = TEXT("synchronous, first");
        const FString AsyncText = TEXT("async, submitted while the synchronous write ran");
        bool bQueuedInside = false;

        const bool bWritten = FSensorExportUtils::Submit(Path,
            [&]()
            {
                bQueuedInside = FRSFileWriterTestAccess::QueueText(CopyTemp(AsyncText), Path);
                return FFileHelper::SaveStringToFile(SyncText, *Path);
            },
            /*bSynchronous*/ true, TEXT(""));
        TestTrue(TEXT("(2) the synchronous write landed"), bWritten);
        TestTrue(TEXT("(2) the async write was queued while the lane was owned"), bQueuedInside);

        TestTrue(TEXT("(2) the queue drained"), FSensorExportUtils::FlushPendingExports(10.0f));
        FString OnDisk;
        FFileHelper::LoadFileToString(OnDisk, *Path);
        TestTrue(FString::Printf(TEXT("(2) the later-submitted async content is the file's final state (got \"%s\")"),
            *OnDisk.Left(64)), OnDisk == AsyncText);
    }

    // Drain before deleting: a write still in flight would recreate the directory.
    FSensorExportUtils::FlushPendingExports(10.0f);
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// A synchronous write stuck behind a blocked lane times out, writes ONCE, and the lane recovers
// ----------------------------------------------------------------------------
//
// An async lane job blocks on an event the test holds. A synchronous write of the same file
// waits SynchronousWaitSeconds (0.2 s here), then — the Error — writes on the calling thread.
// Released, the blocked job lands AFTER it and overwrites it (the documented cost), the
// synchronous write is not run a second time, and the lane is free again: the next synchronous
// write runs on the calling thread. Before the fix the handed-off promise was never set when
// the caller won the claim, and dropping it asserted (~TPromise: check(State->IsComplete()))
// on the drainer thread — a fatal crash, not a failed check.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkSynchronousTimeoutTest,
    "RealisticSensors.Sink.FileSink.SynchronousWriteTimesOutAndWritesOnce",
    TestFlags)

bool FRSSinkSynchronousTimeoutTest::RunTest(const FString& Parameters)
{
    const FString Dir = SinkTestDir() / TEXT("Timeout");
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    const FString Path = Dir / TEXT("stuck.txt");
    const FString Older = TEXT("older, released late");
    const FString Sync = TEXT("synchronous, timed out");

    FEvent* Release = FPlatformProcess::GetSynchEventFromPool(/*bIsManualReset*/ true);
    TestTrue(TEXT("the blocking write was queued"), FSensorExportUtils::Submit(Path,
        [Release, Path, Older]() { Release->Wait(); return FFileHelper::SaveStringToFile(Older, *Path); },
        /*bSynchronous*/ false, TEXT("")));

    AddExpectedErrorPlain(TEXT("behind earlier writes of the same file"), EAutomationExpectedErrorFlags::Contains, 1);
    const double SavedWait = FSensorExportUtils::SynchronousWaitSeconds;
    FSensorExportUtils::SynchronousWaitSeconds = 0.2;
    // Shared, not a stack reference: the write callback may be destroyed on the drainer thread.
    TSharedRef<std::atomic<int32>, ESPMode::ThreadSafe> SyncRuns = MakeShared<std::atomic<int32>, ESPMode::ThreadSafe>(0);
    const bool bWritten = FSensorExportUtils::Submit(Path,
        [SyncRuns, Path, Sync]() { ++(*SyncRuns); return FFileHelper::SaveStringToFile(Sync, *Path); },
        /*bSynchronous*/ true, TEXT(""));
    FSensorExportUtils::SynchronousWaitSeconds = SavedWait;

    TestTrue(TEXT("the timed-out synchronous write reports it landed"), bWritten);
    TestEqual(TEXT("it ran once"), SyncRuns->load(), 1);
    FString OnDisk;
    FFileHelper::LoadFileToString(OnDisk, *Path);
    TestEqual(TEXT("its content is on disk when Submit returns"), OnDisk, Sync);

    Release->Trigger();
    TestTrue(TEXT("released, the queue drains"), FSensorExportUtils::FlushPendingExports(10.0f));
    TestEqual(TEXT("the drainer did not run the synchronous write again"), SyncRuns->load(), 1);
    OnDisk.Reset();
    FFileHelper::LoadFileToString(OnDisk, *Path);
    TestEqual(TEXT("the older queued content lands last (the documented cost of the timeout)"), OnDisk, Older);

    // The lane is gone: a synchronous write now takes the free-lane branch, on this thread.
    const uint32 ThisThread = FPlatformTLS::GetCurrentThreadId();
    uint32 RanOn = 0;
    FSensorExportUtils::Submit(Path, [&RanOn]() { RanOn = FPlatformTLS::GetCurrentThreadId(); return true; },
        /*bSynchronous*/ true, TEXT(""));
    TestEqual(TEXT("the lane was released: the next synchronous write ran on the calling thread"), RanOn, ThisThread);

    FPlatformProcess::ReturnSynchEventToPool(Release);
    FSensorExportUtils::FlushPendingExports(10.0f);
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// output_files entries are the pre-seam strings, whatever the channel's spelling
// ----------------------------------------------------------------------------
//
// Before the seam the manifest entry was the written path (BuildExportFilePath) with the
// export folder and one '/' stripped. GetRelativeFilePath builds it without touching disk;
// the two must agree for the spellings a config can hold.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkManifestEntryTest,
    "RealisticSensors.Sink.ManifestEntryMatchesPreSeamPath",
    TestFlags)

bool FRSSinkManifestEntryTest::RunTest(const FString& Parameters)
{
    const FString Base = SinkTestDir() / TEXT("Manifest");
    const TCHAR* Channels[] = { TEXT("rgb"), TEXT("/rgb"), TEXT("rgb/"), TEXT("rgb\\"), TEXT("") };
    for (const TCHAR* Channel : Channels)
    {
        // The pre-seam computation, verbatim (UCameraSensorBase::ExportFrameMetadata, 8e4401f).
        FString Old = FSensorExportUtils::BuildExportFilePath(Base, Channel, 42, TEXT("png"));
        if (Old.StartsWith(Base))
        {
            Old = Old.RightChop(Base.Len());
            if (Old.StartsWith(TEXT("/")))
            {
                Old = Old.RightChop(1);
            }
        }

        FSensorOutputRecord Record;
        Record.ExportBasePath = Base;
        Record.FrameNumber = 42;
        Record.Channel = Channel;
        Record.Extension = TEXT("png");
        TestEqual(FString::Printf(TEXT("channel \"%s\": the manifest entry is the pre-seam string"), Channel),
            Record.GetRelativeFilePath(), Old);
    }
    IFileManager::Get().DeleteDirectory(*Base, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// Another sink's refusal is not a file failure
// ----------------------------------------------------------------------------
//
// A sink that refuses everything, listed with "files": the instance map and sensor_config
// are written ONCE, with no file Error and no retry. Listed alone: no file is written, and
// nothing file-related is reported (no Error, no retry, no "Exported" claim). Any unexpected
// Error fails the test.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkConfigRecordsProvenanceTest,
    "RealisticSensors.Sink.ConfigRecordsProvenance",
    TestFlags)

bool FRSSinkConfigRecordsProvenanceTest::RunTest(const FString& Parameters)
{
    // Every sensor_config.json says what each of the sensor's sinks did with the data (ISensorSink::DescribeSession,
    // e.g. the ros sink's /clock mode) and who owns the thermal clock (RS ADR-0037).
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Describer(TEXT("rs_test_describer"));
    TScopedSink<FRecordingSink> Quiet(TEXT("rs_test_quiet"));
    Describer->Described = TEXT("clock Never");
    // The recorded owner_physics_clock is read in one mode and again in the other: start in the
    // first, whatever mode this project's DefaultGame.ini starts a world in.
    UThermalWorldSubsystem* Thermal = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!TestNotNull(TEXT("the thermal subsystem exists"), Thermal)) { return false; }
    RealisticSensorsTests::FScopedOwnerPhysicsClock Clock(*Thermal, EThermalOwnerPhysicsClock::FollowOwner);

    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Seg->GetCommonSettings().Sinks = { Describer.Name, Quiet.Name };
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    Describer->Records.Reset();
    Seg->ExportConfigMetadata();

    const FSensorOutputRecord* Config = Describer->Records.FindByPredicate(
        [](const FSensorOutputRecord& R) { return R.FileStem == TEXT("sensor_config"); });
    if (!TestNotNull(TEXT("the sensor_config record reached the sink"), Config))
    {
        return false;
    }
    TSharedPtr<FJsonObject> Root;
    if (!TestTrue(TEXT("sensor_config parses"),
            FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Config->Payload->GetText()), Root) && Root.IsValid()))
    {
        return false;
    }
    const TSharedPtr<FJsonObject>* Sinks = nullptr;
    if (TestTrue(TEXT("sensor_config has sinks"), Root->TryGetObjectField(TEXT("sinks"), Sinks)))
    {
        const TSharedPtr<FJsonObject>* Mine = nullptr;
        TestTrue(TEXT("sinks.rs_test_describer carries its description"),
            (*Sinks)->TryGetObjectField(TEXT("rs_test_describer"), Mine) && (*Mine)->GetStringField(TEXT("described")) == TEXT("clock Never"));
        const TSharedPtr<FJsonObject>* Other = nullptr;
        TestTrue(TEXT("sinks.rs_test_quiet is listed, empty"),
            (*Sinks)->TryGetObjectField(TEXT("rs_test_quiet"), Other) && (*Other)->Values.Num() == 0);
        TestEqual(TEXT("only the sensor's own sinks"), (*Sinks)->Values.Num(), 2);
    }
    TestEqual(TEXT("time_owner: RS keeps its own clock here"), Root->GetStringField(TEXT("time_owner")), FString(TEXT("RS")));
    FString OwnerClock;
    TestTrue(TEXT("owner_physics_clock is recorded"), Root->TryGetStringField(TEXT("owner_physics_clock"), OwnerClock));
    TestEqual(TEXT("owner_physics_clock: the mode the world is in, follow_owner"), OwnerClock, FString(TEXT("follow_owner")));

    // The field is the subsystem's LIVE value when the config is written, not a constant.
    Thermal->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);
    Describer->Records.Reset();
    Seg->ExportConfigMetadata();
    const FSensorOutputRecord* Config2 = Describer->Records.FindByPredicate(
        [](const FSensorOutputRecord& R) { return R.FileStem == TEXT("sensor_config"); });
    TSharedPtr<FJsonObject> Root2;
    FString OwnerClock2;
    TestTrue(TEXT("re-exported after WorldSeconds: owner_physics_clock is world_seconds"),
        Config2 && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Config2->Payload->GetText()), Root2)
            && Root2.IsValid() && Root2->TryGetStringField(TEXT("owner_physics_clock"), OwnerClock2)
            && OwnerClock2 == TEXT("world_seconds"));
    return true;
}

// ----------------------------------------------------------------------------
// game_viewport is in every sensor_config.json
// ----------------------------------------------------------------------------
//
// The game window's size changes what a sensor renders, so the config records the size
// of the sensor's own world's game viewport. A writer never leaves the key out: a world with no
// game viewport (test worlds, commandlets, editor worlds) writes the key, null. The real read of a
// sized viewport needs a game window; the runner check of testbed 2.1c T4 compared it with the
// engine log.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkConfigRecordsGameViewportTest,
    "RealisticSensors.Sink.ConfigRecordsGameViewport",
    TestFlags)

bool FRSSinkConfigRecordsGameViewportTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Recorder(TEXT("rs_test_game_viewport"));
    TestNull(TEXT("precondition: the test world has no game viewport"), Fx.World->GetGameViewport());

    // A camera and a non-camera sensor: the two config writers both go through AddProvenance.
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    for (USceneComponent* Component : { static_cast<USceneComponent*>(Seg), static_cast<USceneComponent*>(Imu) })
    {
        ISensorInterface* Sensor = Cast<ISensorInterface>(Component);
        Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Sensor->GetCommonSettings().Sinks = { Recorder.Name };
        Fx.HostActor->AddInstanceComponent(Component);
        Component->RegisterComponent();
    }
    Recorder->Records.Reset();
    Seg->ExportConfigMetadata();
    Imu->ExportConfigMetadata();

    int32 Configs = 0;
    for (const FSensorOutputRecord& Record : Recorder->Records)
    {
        if (Record.FileStem != TEXT("sensor_config"))
        {
            continue;
        }
        ++Configs;
        TSharedPtr<FJsonObject> Root;
        if (!TestTrue(FString::Printf(TEXT("%s: sensor_config parses"), *Record.SensorName),
                FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Record.Payload->GetText()), Root) && Root.IsValid()))
        {
            continue;
        }
        const TSharedPtr<FJsonValue> Viewport = Root->TryGetField(TEXT("game_viewport"));
        if (TestTrue(FString::Printf(TEXT("%s: game_viewport is written"), *Record.SensorName), Viewport.IsValid()))
        {
            TestTrue(FString::Printf(TEXT("%s: game_viewport is null with no game viewport"), *Record.SensorName),
                Viewport->IsNull());
        }
    }
    TestEqual(TEXT("both sensors' configs reached the sink"), Configs, 2);
    return true;
}

// ----------------------------------------------------------------------------
// main_viewport_rendered: false when the sensor's world's game viewport skips the world render, else true
// ----------------------------------------------------------------------------
//
// A skipped main view changes the cube sensor's images (Core/MainViewportSwitch.h), so a config
// written then records it, and every other config records true (written always since testbed perf 3d
// step 7). What is read is the sensor world's OWN viewport flag, whoever set it: the test sets it
// on a transient viewport given to the fixture's world context, with rs.MainViewport.Render left at
// 1, and the console variable alone (0 with no viewport in the world) records true. In a running
// session the opening state is every config's, segmentation's fresh session-end one included.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkConfigRecordsMainViewportFromItsWorldTest,
    "RealisticSensors.Sink.ConfigRecordsMainViewportFromItsWorld",
    TestFlags)

bool FRSSinkConfigRecordsMainViewportFromItsWorldTest::RunTest(const FString& Parameters)
{
    IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("rs.MainViewport.Render"));
    if (!TestNotNull(TEXT("rs.MainViewport.Render exists"), CVar))
    {
        return false;
    }
    if (!TestEqual(TEXT("precondition: the switch is at its default"), CVar->GetInt(), 1))
    {
        return false;
    }

    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Recorder(TEXT("rs_test_main_viewport"));
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("the world subsystem exists"), WS)
        || !TestNull(TEXT("precondition: the test world has no game viewport"), Fx.World->GetGameViewport()))
    {
        return false;
    }
    // NOTE: the engine as outer (UGameViewportClient is Within=Engine; see MainViewportSwitchTests.cpp).
    UGameViewportClient* Viewport = NewObject<UGameViewportClient>(GEngine, NAME_None, RF_Transient);
    // The world context gives the viewport back before the fixture destroys the world, the switch goes back to 1.
    struct FRestore
    {
        FWorldContext* Context;
        IConsoleVariable* CVar;
        ~FRestore() { Context->GameViewport = nullptr; CVar->Set(1, ECVF_SetByCode); }
    } Restore{Fx.WorldContext, CVar};

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Imu->GetCommonSettings().Sinks = { Recorder.Name };
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();

    /** main_viewport_rendered of every sensor_config record so far: "absent" / "false" / "true" / "<not a bool>". */
    auto RenderedOfConfigs = [&Recorder]()
    {
        TArray<FString> Values;
        for (const FSensorOutputRecord& Record : Recorder->Records)
        {
            TSharedPtr<FJsonObject> Root;
            if (Record.FileStem != TEXT("sensor_config")
                || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Record.Payload->GetText()), Root) || !Root.IsValid())
            {
                continue;
            }
            bool bRendered = true;
            Values.Add(!Root->HasField(TEXT("main_viewport_rendered")) ? FString(TEXT("absent"))
                : Root->TryGetBoolField(TEXT("main_viewport_rendered"), bRendered) ? FString(bRendered ? TEXT("true") : TEXT("false"))
                : FString(TEXT("<not a bool>")));
        }
        return Values;
    };
    /** The IMU's one config now (outside a session: a fresh read). */
    auto ImuConfigNow = [&Recorder, Imu, &RenderedOfConfigs]()
    {
        Recorder->Records.Reset();
        Imu->ExportConfigMetadata();
        return FString::Join(RenderedOfConfigs(), TEXT(","));
    };

    TestEqual(TEXT("no viewport, switch at 1: true"), ImuConfigNow(), FString(TEXT("true")));
    CVar->Set(0, ECVF_SetByCode);
    TestEqual(TEXT("the switch alone (0) with no viewport in the world: true"), ImuConfigNow(), FString(TEXT("true")));
    CVar->Set(1, ECVF_SetByCode);

    Fx.WorldContext->GameViewport = Viewport;
    TestTrue(TEXT("precondition: the world's game viewport is the test's"), Fx.World->GetGameViewport() == Viewport);
    TestEqual(TEXT("a viewport that renders: true"), ImuConfigNow(), FString(TEXT("true")));
    Viewport->bDisableWorldRendering = true;
    TestEqual(TEXT("its flag set by other code, switch at 1: false"), ImuConfigNow(), FString(TEXT("false")));
    Viewport->bDisableWorldRendering = false;
    TestEqual(TEXT("rendering again: true"), ImuConfigNow(), FString(TEXT("true")));

    // In a session: the state at the session's first config, for every config of the session.
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    Seg->Config.bEnableInstanceOutput = true;   // its session end writes a fresh config
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    WS->Sinks = { Recorder.Name };
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));
    Recorder->Records.Reset();
    Viewport->bDisableWorldRendering = true;
    if (!TestTrue(TEXT("StartRecording"), WS->StartRecording(ERSRecordingMode::Manual, 0.125f,
            TEXT("SinkSessionMainViewport"), TEXT("RealisticSensorsTests"))))
    {
        return false;
    }
    const FString SessionRoot = WS->GetCurrentSession().OutputPath;
    TestTrue(TEXT("a running session's configs are written"), FSensorOutput::HasRunningSessionConfigs());
    const int32 AtStart = RenderedOfConfigs().Num();
    TestTrue(TEXT("precondition: the session start wrote a config"), AtStart >= 1);
    Viewport->bDisableWorldRendering = false;   // a mid-session change
    WS->StopRecording();
    const TArray<FString> Values = RenderedOfConfigs();
    TestTrue(TEXT("precondition: the session end wrote configs (the restated one and segmentation's fresh one)"),
        Values.Num() >= AtStart + 2);
    for (int32 i = 0; i < Values.Num(); ++i)
    {
        TestEqual(FString::Printf(TEXT("session config %d of %d: the opening state"), i + 1, Values.Num()),
            Values[i], FString(TEXT("false")));
    }

    IFileManager::Get().DeleteDirectory(*SessionRoot, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// game_viewport: a session's configs all record the size read at its first
// ----------------------------------------------------------------------------
//
// At PIE stop (and a -game window close) the engine clears the game viewport BEFORE the world's
// EndPlay ends the RS session, and segmentation with instance output writes a FRESH config at
// session end: read then, it said null beside the others' opening size, and
// rs_client.testing.session_viewport refused the session. The viewport is injected with the test
// hook (test worlds have none), and taken away before the session ends.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkConfigGameViewportIsTheSessionsTest,
    "RealisticSensors.Sink.ConfigGameViewportIsTheSessions",
    TestFlags)

bool FRSSinkConfigGameViewportIsTheSessionsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("the world subsystem exists"), WS)) { return false; }
    TScopedSink<FRecordingSink> Recorder(TEXT("rs_test_session_viewport"));
    WS->Sinks = { Recorder.Name };
    struct FClearOverride { ~FClearOverride() { FSensorOutput::ClearGameViewportOverrideForTest(); } } ClearOnReturn;

    /** game_viewport of every sensor_config record of Seg so far, as "WxH" / "null" / "<missing>". */
    auto ViewportsOfConfigs = [&Recorder]()
    {
        TArray<FString> Values;
        for (const FSensorOutputRecord& Record : Recorder->Records)
        {
            TSharedPtr<FJsonObject> Root;
            if (Record.FileStem != TEXT("sensor_config")
                || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Record.Payload->GetText()), Root) || !Root.IsValid())
            {
                continue;
            }
            const TSharedPtr<FJsonValue> Value = Root->TryGetField(TEXT("game_viewport"));
            const TSharedPtr<FJsonObject>* Size = nullptr;
            Values.Add(!Value.IsValid() ? FString(TEXT("<missing>")) : Value->IsNull() ? FString(TEXT("null"))
                : Value->TryGetObject(Size) ? FString::Printf(TEXT("%dx%d"),
                    (*Size)->GetIntegerField(TEXT("width")), (*Size)->GetIntegerField(TEXT("height")))
                : FString(TEXT("<not an object>")));
        }
        return Values;
    };

    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    Seg->Config.bEnableInstanceOutput = true;   // its session end writes a fresh config
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));

    FSensorOutput::SetGameViewportOverrideForTest(FIntPoint(1280, 720));
    if (!TestTrue(TEXT("StartRecording"), WS->StartRecording(ERSRecordingMode::Manual, 0.125f,
            TEXT("SinkSessionViewport"), TEXT("RealisticSensorsTests"))))
    {
        return false;
    }
    const FString SessionRoot = WS->GetCurrentSession().OutputPath;
    const int32 AtStart = ViewportsOfConfigs().Num();
    TestTrue(TEXT("precondition: the session start wrote a config"), AtStart >= 1);

    // What a PIE stop does: the viewport is gone before the session ends.
    FSensorOutput::SetGameViewportOverrideForTest(TOptional<FIntPoint>());
    WS->StopRecording();
    const TArray<FString> Values = ViewportsOfConfigs();
    TestTrue(TEXT("precondition: the session end wrote configs (the restated one and segmentation's fresh one)"),
        Values.Num() >= AtStart + 2);
    for (int32 i = 0; i < Values.Num(); ++i)
    {
        TestEqual(FString::Printf(TEXT("config %d of %d: the session's opening game_viewport"), i + 1, Values.Num()),
            Values[i], FString(TEXT("1280x720")));
    }

    // Outside a session the read is fresh: the sensor's world has no viewport now.
    Recorder->Records.Reset();
    Seg->ExportConfigMetadata();
    TestEqual(TEXT("after the session: a fresh read, null"), FString::Join(ViewportsOfConfigs(), TEXT(",")), FString(TEXT("null")));

    IFileManager::Get().DeleteDirectory(*SessionRoot, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSinkRefusingSinkNotAFileFailureTest,
    "RealisticSensors.Sink.RefusingSinkIsNotAFileFailure",
    TestFlags)

bool FRSSinkRefusingSinkNotAFileFailureTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Refuser(TEXT("rs_test_refuse_all"));
    Refuser->bAccept = false;

    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Seg->Config.bEnableInstanceOutput = true;
    const FString OutDir = SinkTestDir() / TEXT("Refuse");
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Seg->GetCommonSettings().OutputPath = OutDir;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();

    auto MapRecordsSeen = [&]()
    {
        int32 N = 0;
        for (const FSensorOutputRecord& R : Refuser->Records) { N += (R.FileStem == TEXT("instance_map")) ? 1 : 0; }
        return N;
    };
    const FString MapPath = OutDir / TEXT("instance_map.json");
    const FString ConfigPath = OutDir / TEXT("sensor_config.json");

    // Refuser + files
    {
        Seg->GetCommonSettings().Sinks = { Refuser.Name, FName(RS::FileSinkName) };
        FLogCapture Log;
        Seg->ExportInstanceMap();
        Seg->ExportConfigMetadata();
        Seg->FlushDeferredMetadata();
        RS::AdvanceRetryClockForTest(1.1);             // past any retry interval
        Seg->FlushDeferredMetadata();

        TestEqual(TEXT("[refuser+files] the map reached the refusing sink ONCE (no retry)"), MapRecordsSeen(), 1);
        TestFalse(TEXT("[refuser+files] nothing is pending for retry"), Seg->PendingMap.IsSet());
        TestEqual(TEXT("[refuser+files] no file failure counted"), Seg->MapWriteFailures, 0);
        TestTrue(TEXT("[refuser+files] the map is on disk"), FPaths::FileExists(MapPath));
        TestTrue(TEXT("[refuser+files] sensor_config is on disk"), FPaths::FileExists(ConfigPath));
        TestEqual(TEXT("[refuser+files] the map's success is logged once"), Log.Count(TEXT("Exported instance_map.json")), 1);
        TestEqual(TEXT("[refuser+files] sensor_config's success is logged once"), Log.Count(TEXT("Exported sensor config")), 1);
        TestEqual(TEXT("[refuser+files] no file failure reported"), Log.Count(TEXT("Failed to write")), 0);
        TestEqual(TEXT("[refuser+files] the refusals are logged once, as the sink's, not per record"),
            Log.Count(TEXT("sink 'rs_test_refuse_all' refused")), 1);
    }

    // Refuser alone: no file sink, so nothing file-related at all.
    {
        IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
        Refuser->Records.Reset();
        Seg->GetCommonSettings().Sinks = { Refuser.Name };
        FLogCapture Log;
        Seg->ExportInstanceMap();
        Seg->ExportConfigMetadata();
        RS::AdvanceRetryClockForTest(1.1);
        Seg->FlushDeferredMetadata();

        TestEqual(TEXT("[refuser only] no claim that the map was exported"), Log.Count(TEXT("Exported instance_map.json")), 0);
        TestEqual(TEXT("[refuser only] no claim that sensor_config was exported"), Log.Count(TEXT("Exported sensor config")), 0);
        TestEqual(TEXT("[refuser only] no file failure reported"), Log.Count(TEXT("Failed to write")), 0);

        TestEqual(TEXT("[refuser only] the map reached the refusing sink ONCE (no retry)"), MapRecordsSeen(), 1);
        TestFalse(TEXT("[refuser only] nothing is pending for retry"), Seg->PendingMap.IsSet());
        TestEqual(TEXT("[refuser only] no file failure counted"), Seg->MapWriteFailures, 0);
        TestFalse(TEXT("[refuser only] no map file"), FPaths::FileExists(MapPath));
        TestFalse(TEXT("[refuser only] no sensor_config file"), FPaths::FileExists(ConfigPath));
    }

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
