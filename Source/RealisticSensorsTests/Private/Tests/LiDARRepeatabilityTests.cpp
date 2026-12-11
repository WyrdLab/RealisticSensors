// A LiDAR's files are repeatable: two sessions over the same scene are the same bytes
// (RS ADR-0040, "what step 1 needs first").
//
// PURPOSE
// A byte-for-byte reference recording needs two identical runs to write identical files. The
// LiDAR did not: hits took the next free slot from a parallel loop (point order followed thread
// timing), `instance_id` was the hit component's engine object index, the noise stream was
// seeded from the engine's global generator at init, and the scan (rotation angle, sweep id,
// non-repetitive phase) carried over from the previous session. These tests run one sensor
// through sessions back to back against static boxes and compare what reached disk.
//
//   LiDAR.Repeat.SessionsAreByteIdentical   two sessions, same scene and intervals, other world
//                                           times: every CSV / .bin / .label is the same bytes and
//                                           the frame metadata is equal apart from its time
//                                           fields — Rotating and NonRepetitive, noise off
//   LiDAR.Repeat.PointsAreInRayOrder        a frame's points are in the order the rays were
//                                           generated (channel by channel), not arrival order
//   LiDAR.Repeat.InstanceIdsArePerSession   ids are 1..N in first-hit order, the same component
//                                           keeps its id from frame to frame, and a new session
//                                           starts from 1 again
//   LiDAR.Repeat.LabelInstanceIdsSaturate   an id above 65535 is 65535 in the .label's 16-bit field
//                                           (not wrapped to 0 = none), with one Warning a session
//   LiDAR.Repeat.NoiseFollowsTheSeed        with the noise model on: the same seed writes the
//                                           same files in two sessions, another seed other
//                                           files; the seed is in sensor_config.json
//   LiDAR.Repeat.NoiseIsPerRay              a ray's noise does not depend on any other ray: with
//                                           one collider removed, every point on the others is
//                                           the same noisy value it was
//   LiDAR.Repeat.RangeNoiseIsGaussian       RangeNoiseSigma is a sigma: the range error has that
//                                           standard deviation and a Gaussian's tails
//   LiDAR.Repeat.IntensityDropOffAloneDrops DropOffIntensityLimit works with no other noise
//                                           option set: points below the limit are thinned,
//                                           points at or above it all stay
//   LiDAR.Repeat.SliceCapWarnsOncePerSession  the "exceeds one slice" Warning is per session, not
//                                           per sensor lifetime
//
// The world is the transient test world: its physics scene answers line traces for registered
// box components without a tick, so no map and no renderer is needed (-nullrhi).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.LiDAR.Repeat; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorFileSink.h"
#include "Core/SensorOutput.h"
#include "Core/SensorSink.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "LiDARSensors/LiDARSensor.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#if WITH_DEV_AUTOMATION_TESTS

/** ULiDARSensor's automation fence (its friend). */
struct FRSLiDARTestAccess
{
    /** The id the session's next newly hit component gets. */
    static uint32& NextInstanceId(ULiDARSensor* Lidar) { return Lidar->NextSessionInstanceId; }
};

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FString RepeatTestDir(const TCHAR* Leaf)
    {
        return FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                               TEXT("RealisticSensorsTests"), TEXT("LiDARRepeat"), Leaf);
    }

    /** Four blocking boxes round the origin, 5 m out on +X, +Y, -X, -Y (in that order: the order
     *  a rotating scan that starts at azimuth 0 first meets them), each tagged with its own class
     *  (RS_Seg=10, 20, 30, 40) so a point's class says which box it hit. Each is the engine's cube
     *  mesh scaled to the box: the world labels MESH components from their tags while the LiDAR reads
     *  labels (RS ADR-0051), as segmentation always did. */
    struct FBoxScene
    {
        TArray<UStaticMeshComponent*> Boxes;

        explicit FBoxScene(UWorld* World)
        {
            UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));   // 100 cm, centred
            const FVector Centres[] = { FVector(500, 0, 0), FVector(0, 500, 0), FVector(-500, 0, 0), FVector(0, -500, 0) };
            for (int32 i = 0; i < UE_ARRAY_COUNT(Centres); ++i)
            {
                AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(Centres[i], FRotator::ZeroRotator);
                UStaticMeshComponent* Box = Actor->GetStaticMeshComponent();
                Box->SetMobility(EComponentMobility::Movable);   // before SetStaticMesh: a Static component refuses it
                Box->SetStaticMesh(Cube);
                const FVector Extent = i % 2 == 0 ? FVector(50, 300, 300) : FVector(300, 50, 300);
                Box->SetWorldScale3D(Extent / 50.0);
                Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
                Box->SetCollisionResponseToAllChannels(ECR_Block);
                Actor->Tags.Add(FName(*FString::Printf(TEXT("RS_Seg=%d"), 10 * (i + 1))));
                Boxes.Add(Box);
            }
        }
    };

    /** A Manual LiDAR at the world origin writing every point format under OutDir. */
    ULiDARSensor* MakeLidar(RealisticSensorsTests::FControllerFixture& Fx, const FString& OutDir, EScanMode Mode)
    {
        ULiDARSensor* Lidar = NewObject<ULiDARSensor>(Fx.HostActor);
        Lidar->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Lidar->GetCommonSettings().OutputPath = OutDir;      // absolute: used as-is
        Lidar->Outputs.Reset();
        Lidar->Outputs.Add(FLiDAROutputConfig(true, TEXT("csv"), ELiDAROutputType::PointCloudCSV));
        Lidar->Outputs.Add(FLiDAROutputConfig(true, TEXT("bin"), ELiDAROutputType::PointCloudBin));
        Lidar->Outputs.Add(FLiDAROutputConfig(true, TEXT("label"), ELiDAROutputType::SemanticLabels));
        Lidar->bShowScanPreview = false;
        Lidar->LabelConfig.bEnableSemanticLabels = true;
        Lidar->ScanConfig.ScanMode = Mode;
        Lidar->ScanConfig.Channels = 8;
        Lidar->ScanConfig.UpperFOV = 10.0f;
        Lidar->ScanConfig.LowerFOV = -10.0f;
        Lidar->ScanConfig.HorizontalFOV = 360.0f;
        Lidar->ScanConfig.RotationFrequency = 10.0f;         // 225 degrees in one 0.0625 s frame
        Lidar->ScanConfig.IntegrationPeriod = 0.125f;        // NonRepetitive: a sweep is two frames
        Lidar->ScanConfig.PointsPerSecond = 160000;          // 10000 rays a frame: a parallel loop
        Fx.HostActor->AddInstanceComponent(Lidar);
        Lidar->RegisterComponent();
        return Lidar;
    }

    constexpr int32 FramesPerSession = 4;
    constexpr double FrameSeconds = 0.0625;

    /** What one session left on disk, read back after its exports were flushed. */
    struct FSessionFiles
    {
        TArray<TArray<uint8>> Csv, Bin, Label;
        /** Frame metadata with its time fields removed, re-serialized. */
        TArray<FString> MetaNoTime;
        bool bComplete = true;
    };

    FString MetadataWithoutTime(const FString& Path)
    {
        FString Text;
        TSharedPtr<FJsonObject> Root;
        if (!FFileHelper::LoadFileToString(Text, *Path)
            || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid())
        {
            return FString();
        }
        Root->RemoveField(TEXT("capture_start_ns"));
        Root->RemoveField(TEXT("capture_end_ns"));
        FString Out;
        FJsonSerializer::Serialize(Root.ToSharedRef(), TJsonWriterFactory<>::Create(&Out));
        return Out;
    }

    /**
     * One session on an initialized sensor: the session-start hook, then FramesPerSession
     * captures FrameSeconds apart starting at StartSeconds (the first has no interval). The
     * folder is emptied first, so everything read back is this session's.
     */
    FSessionFiles RunSession(ULiDARSensor* Lidar, double StartSeconds)
    {
        const FString OutDir = Lidar->GetExportBasePath();
        FSensorExportUtils::FlushPendingExports(10.0f);
        IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);

        static_cast<ISensorInterface*>(Lidar)->OnRecordingSessionStarted();
        int64 PreviousNs = INDEX_NONE;
        for (int32 Frame = 0; Frame < FramesPerSession; ++Frame)
        {
            const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, StartSeconds + Frame * FrameSeconds, PreviousNs);
            PreviousNs = Timing.CaptureEndNs;
            Lidar->PerformCapture(Timing);
        }
        FSensorExportUtils::FlushPendingExports(10.0f);

        FSessionFiles Files;
        for (int32 Frame = 0; Frame < FramesPerSession; ++Frame)
        {
            Files.bComplete &= FFileHelper::LoadFileToArray(Files.Csv.AddDefaulted_GetRef(), *Lidar->GetExportPath(TEXT("csv"), Frame, TEXT("csv")));
            Files.bComplete &= FFileHelper::LoadFileToArray(Files.Bin.AddDefaulted_GetRef(), *Lidar->GetExportPath(TEXT("bin"), Frame, TEXT("bin")));
            Files.bComplete &= FFileHelper::LoadFileToArray(Files.Label.AddDefaulted_GetRef(), *Lidar->GetExportPath(TEXT("label"), Frame, TEXT("label")));
            Files.MetaNoTime.Add(MetadataWithoutTime(
                Lidar->GetExportPath(Lidar->GetCommonSettings().MetadataSubfolder, Frame, TEXT("json"))));
            Files.bComplete &= !Files.MetaNoTime.Last().IsEmpty();
        }
        return Files;
    }

    /** One CSV point row's columns the tests read. */
    struct FCsvPoint
    {
        double X = 0.0, Y = 0.0, Z = 0.0;
        double Intensity = 0.0;
        int32 ClassId = 0;
        int64 InstanceId = 0;
        int32 ChannelId = 0;
        /** The row as written, less its instance_id cell (ids shift when a component is not hit). */
        FString RowWithoutInstanceId;

        /** Range in cm (the file is in metres). */
        double RangeCm() const { return 100.0 * FMath::Sqrt(X * X + Y * Y + Z * Z); }
    };

    TArray<FCsvPoint> ParseCsv(const TArray<uint8>& Bytes)
    {
        FString Text;
        FFileHelper::BufferToString(Text, Bytes.GetData(), Bytes.Num());
        TArray<FString> Lines;
        Text.ParseIntoArrayLines(Lines);
        TArray<FCsvPoint> Points;
        for (int32 i = 1; i < Lines.Num(); ++i)     // line 0 is the header
        {
            TArray<FString> Cells;
            Lines[i].ParseIntoArray(Cells, TEXT(","), /*CullEmpty*/ false);
            if (Cells.Num() < 11) { continue; }
            FCsvPoint& P = Points.AddDefaulted_GetRef();
            P.X = FCString::Atod(*Cells[0]);
            P.Y = FCString::Atod(*Cells[1]);
            P.Z = FCString::Atod(*Cells[2]);
            P.Intensity = FCString::Atod(*Cells[6]);
            P.ClassId = FCString::Atoi(*Cells[8]);
            P.InstanceId = FCString::Atoi64(*Cells[9]);
            P.ChannelId = FCString::Atoi(*Cells[10]);
            Cells.RemoveAt(9);
            P.RowWithoutInstanceId = FString::Join(Cells, TEXT(","));
        }
        return Points;
    }

    /** The distinct instance ids of a frame, in the order they first appear in its file. */
    TArray<int64> IdsInFirstAppearanceOrder(const TArray<FCsvPoint>& Points)
    {
        TArray<int64> Ids;
        for (const FCsvPoint& P : Points) { Ids.AddUnique(P.InstanceId); }
        return Ids;
    }

    FString JoinIds(const TArray<int64>& Ids)
    {
        return FString::JoinBy(Ids, TEXT(","), [](int64 Id) { return FString::Printf(TEXT("%lld"), Id); });
    }

    /** Frames of A and B that differ in any point file; -1 when a session is incomplete. */
    int32 CountDifferingFrames(const FSessionFiles& A, const FSessionFiles& B)
    {
        if (!A.bComplete || !B.bComplete) { return -1; }
        int32 Differing = 0;
        for (int32 Frame = 0; Frame < FramesPerSession; ++Frame)
        {
            Differing += (A.Csv[Frame] != B.Csv[Frame] || A.Bin[Frame] != B.Bin[Frame] || A.Label[Frame] != B.Label[Frame]) ? 1 : 0;
        }
        return Differing;
    }

    void TestSessionsEqual(FAutomationTestBase& T, const FString& What, const FSessionFiles& A, const FSessionFiles& B)
    {
        if (!T.TestTrue(What + TEXT(": both sessions wrote every file"), A.bComplete && B.bComplete))
        {
            return;
        }
        for (int32 Frame = 0; Frame < FramesPerSession; ++Frame)
        {
            const FString F = FString::Printf(TEXT("%s, frame %d"), *What, Frame);
            T.TestTrue(F + TEXT(": the CSV is the same bytes"), A.Csv[Frame] == B.Csv[Frame]);
            T.TestTrue(F + TEXT(": the .bin is the same bytes"), A.Bin[Frame] == B.Bin[Frame]);
            T.TestTrue(F + TEXT(": the .label is the same bytes"), A.Label[Frame] == B.Label[Frame]);
            T.TestEqual(F + TEXT(": the metadata is equal apart from its time fields"), A.MetaNoTime[Frame], B.MetaNoTime[Frame]);
        }
    }
}

// ----------------------------------------------------------------------------
// Two sessions back to back are the same bytes
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLiDARRepeatSessionsTest,
    "RealisticSensors.LiDAR.Repeat.SessionsAreByteIdentical", TestFlags)

bool FRSLiDARRepeatSessionsTest::RunTest(const FString& Parameters)
{
    const TPair<EScanMode, const TCHAR*> Modes[] = {
        { EScanMode::Rotating, TEXT("Rotating") },
        { EScanMode::NonRepetitive, TEXT("NonRepetitive") },
    };
    for (const TPair<EScanMode, const TCHAR*>& Mode : Modes)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        FBoxScene Scene(Fx.World);
        ULiDARSensor* Lidar = MakeLidar(Fx, RepeatTestDir(Mode.Value), Mode.Key);
        static_cast<ISensorInterface*>(Lidar)->InitializeSensor();   // protected in the sensor, public in the interface

        // The second session starts 8 s later and mid-scan: only the intervals are the same.
        const FSessionFiles A = RunSession(Lidar, 1.0);
        const FSessionFiles B = RunSession(Lidar, 9.0);

        // The comparison must be of real point clouds: frame 0 is the declared empty warm-up,
        // every later frame holds thousands of hits.
        if (A.bComplete)
        {
            TestEqual(FString::Printf(TEXT("%s: frame 0 (no interval) has no points"), Mode.Value), ParseCsv(A.Csv[0]).Num(), 0);
            for (int32 Frame = 1; Frame < FramesPerSession; ++Frame)
            {
                const int32 Points = ParseCsv(A.Csv[Frame]).Num();
                TestTrue(FString::Printf(TEXT("%s: frame %d holds a real point cloud (%d points)"), Mode.Value, Frame, Points), Points > 1000);
            }
        }
        TestSessionsEqual(*this, Mode.Value, A, B);

        static_cast<ISensorInterface*>(Lidar)->ShutdownSensor();
        IFileManager::Get().DeleteDirectory(*RepeatTestDir(Mode.Value), /*RequireExists*/ false, /*Tree*/ true);
    }
    return true;
}

// ----------------------------------------------------------------------------
// Points are written in ray order
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLiDARRepeatRayOrderTest,
    "RealisticSensors.LiDAR.Repeat.PointsAreInRayOrder", TestFlags)

bool FRSLiDARRepeatRayOrderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FBoxScene Scene(Fx.World);
    ULiDARSensor* Lidar = MakeLidar(Fx, RepeatTestDir(TEXT("RayOrder")), EScanMode::Rotating);
    static_cast<ISensorInterface*>(Lidar)->InitializeSensor();
    const FSessionFiles Files = RunSession(Lidar, 1.0);
    if (!TestTrue(TEXT("the session wrote every file"), Files.bComplete))
    {
        return false;
    }

    // A rotating scan generates its rays channel by channel (ComputeBeamDirections_Rotating:
    // Index = Channel * PointsPerChannel + Point), so in ray order the channel never goes down.
    for (int32 Frame = 1; Frame < FramesPerSession; ++Frame)
    {
        const TArray<FCsvPoint> Points = ParseCsv(Files.Csv[Frame]);
        int32 Descents = 0;
        TSet<int32> Channels;
        for (int32 i = 0; i < Points.Num(); ++i)
        {
            Channels.Add(Points[i].ChannelId);
            Descents += (i > 0 && Points[i].ChannelId < Points[i - 1].ChannelId) ? 1 : 0;
        }
        TestEqual(FString::Printf(TEXT("frame %d: every channel returned points"), Frame), Channels.Num(), 8);
        TestEqual(FString::Printf(TEXT("frame %d: channel_id never goes down the file (%d points)"), Frame, Points.Num()), Descents, 0);

        // The .bin and .label are the same points in the same order: one record a CSV row.
        TestEqual(FString::Printf(TEXT("frame %d: the .bin holds one point a CSV row"), Frame), Files.Bin[Frame].Num(), Points.Num() * 16);
        TestEqual(FString::Printf(TEXT("frame %d: the .label holds one label a CSV row"), Frame), Files.Label[Frame].Num(), Points.Num() * 4);
        int32 LabelMismatches = 0;
        const uint32* Labels = reinterpret_cast<const uint32*>(Files.Label[Frame].GetData());
        for (int32 i = 0; i < Points.Num() && Files.Label[Frame].Num() == Points.Num() * 4; ++i)
        {
            LabelMismatches += (static_cast<int64>(Labels[i] >> 16) != Points[i].InstanceId
                                || static_cast<int32>(Labels[i] & 0xFFFF) != Points[i].ClassId) ? 1 : 0;
        }
        TestEqual(FString::Printf(TEXT("frame %d: label i is CSV row i's class and instance"), Frame), LabelMismatches, 0);
    }

    static_cast<ISensorInterface*>(Lidar)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*RepeatTestDir(TEXT("RayOrder")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// instance_id: 1..N in first-hit order, kept across frames, restarted per session
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLiDARRepeatInstanceIdsTest,
    "RealisticSensors.LiDAR.Repeat.InstanceIdsArePerSession", TestFlags)

bool FRSLiDARRepeatInstanceIdsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FBoxScene Scene(Fx.World);
    ULiDARSensor* Lidar = MakeLidar(Fx, RepeatTestDir(TEXT("InstanceIds")), EScanMode::Rotating);
    static_cast<ISensorInterface*>(Lidar)->InitializeSensor();

    // The scan starts at azimuth 0 (+X) and turns towards +Y, 225 degrees a frame. Frame 1 covers
    // 0..225: the +X box, then +Y, then -X. Frame 2 covers 225..450: the -Y box (new), then +X and
    // +Y again. The stencil value (class) says which box a point is on: 10, 20, 30, 40.
    for (const TCHAR* Session : { TEXT("first"), TEXT("second") })
    {
        const FSessionFiles Files = RunSession(Lidar, 1.0);
        if (!TestTrue(FString::Printf(TEXT("%s session wrote every file"), Session), Files.bComplete))
        {
            return false;
        }
        const TArray<FCsvPoint> Frame1 = ParseCsv(Files.Csv[1]);
        const TArray<FCsvPoint> Frame2 = ParseCsv(Files.Csv[2]);
        TestEqual(FString::Printf(TEXT("%s session, frame 1: ids are 1, 2, 3 in first-hit order"), Session),
            JoinIds(IdsInFirstAppearanceOrder(Frame1)), FString(TEXT("1,2,3")));
        TestEqual(FString::Printf(TEXT("%s session, frame 2: the new box takes the next id, the others keep theirs"), Session),
            JoinIds(IdsInFirstAppearanceOrder(Frame2)), FString(TEXT("4,1,2")));

        // One id, one component, in every frame of the session: id k is the box with class 10 k.
        int32 WrongBox = 0;
        int32 Checked = 0;
        for (int32 Frame = 1; Frame < FramesPerSession; ++Frame)
        {
            for (const FCsvPoint& P : ParseCsv(Files.Csv[Frame]))
            {
                ++Checked;
                WrongBox += (P.ClassId != 10 * P.InstanceId) ? 1 : 0;
            }
        }
        TestTrue(FString::Printf(TEXT("%s session: points were checked (%d)"), Session, Checked), Checked > 1000);
        TestEqual(FString::Printf(TEXT("%s session: an id names the same component in every frame"), Session), WrongBox, 0);
    }

    static_cast<ISensorInterface*>(Lidar)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*RepeatTestDir(TEXT("InstanceIds")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// .label: an instance id above 65535 saturates, it does not wrap
// ----------------------------------------------------------------------------
//
// The .label instance field is 16 bits and was the id's low 16 bits: id 65536 became 0 ("no
// instance") and 65537 became 1, another component's id. The session's ids are started just
// below the limit here; the four boxes then take 65534, 65535, 65536 and 65537.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLiDARRepeatLabelSaturationTest,
    "RealisticSensors.LiDAR.Repeat.LabelInstanceIdsSaturate", TestFlags)

bool FRSLiDARRepeatLabelSaturationTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FBoxScene Scene(Fx.World);
    const FString OutDir = RepeatTestDir(TEXT("LabelSaturation"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    ULiDARSensor* Lidar = MakeLidar(Fx, OutDir, EScanMode::Rotating);
    ISensorInterface* Sensor = Lidar;
    Sensor->InitializeSensor();

    // One Warning for the session, though frames 1, 2 and 3 all hold saturated ids.
    AddExpectedMessagePlain(TEXT("instance ids above 65535"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

    Sensor->OnRecordingSessionStarted();
    FRSLiDARTestAccess::NextInstanceId(Lidar) = 65534;
    int64 PreviousNs = INDEX_NONE;
    for (int32 Frame = 0; Frame < FramesPerSession; ++Frame)
    {
        const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + Frame * FrameSeconds, PreviousNs);
        PreviousNs = Timing.CaptureEndNs;
        Lidar->PerformCapture(Timing);
    }
    FSensorExportUtils::FlushPendingExports(10.0f);

    TSet<int64> CsvIds;
    int32 Wrong = 0, Zero = 0, Checked = 0;
    for (int32 Frame = 1; Frame < FramesPerSession; ++Frame)
    {
        TArray<uint8> CsvBytes, LabelBytes;
        if (!TestTrue(FString::Printf(TEXT("frame %d: the CSV and .label are on disk"), Frame),
                FFileHelper::LoadFileToArray(CsvBytes, *Lidar->GetExportPath(TEXT("csv"), Frame, TEXT("csv")))
                && FFileHelper::LoadFileToArray(LabelBytes, *Lidar->GetExportPath(TEXT("label"), Frame, TEXT("label")))))
        {
            return false;
        }
        const TArray<FCsvPoint> Points = ParseCsv(CsvBytes);
        if (!TestEqual(FString::Printf(TEXT("frame %d: one label a CSV row"), Frame), LabelBytes.Num(), Points.Num() * 4))
        {
            return false;
        }
        const uint32* Labels = reinterpret_cast<const uint32*>(LabelBytes.GetData());
        for (int32 i = 0; i < Points.Num(); ++i)
        {
            CsvIds.Add(Points[i].InstanceId);
            const int64 InLabel = Labels[i] >> 16;
            Zero += InLabel == 0 ? 1 : 0;
            Wrong += InLabel != FMath::Min<int64>(Points[i].InstanceId, 65535) ? 1 : 0;
            ++Checked;
        }
    }
    TArray<int64> Ids = CsvIds.Array();
    Ids.Sort();
    TestEqual(TEXT("the CSV carries the four ids whole"), JoinIds(Ids), FString(TEXT("65534,65535,65536,65537")));
    TestTrue(FString::Printf(TEXT("labels were checked (%d)"), Checked), Checked > 1000);
    TestEqual(TEXT("no labelled point reads instance 0 (none)"), Zero, 0);
    TestEqual(TEXT("each .label instance is the id, or 65535 when the id is larger"), Wrong, 0);

    Sensor->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// Noise: the same seed is the same files, another seed is other files
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLiDARRepeatNoiseSeedTest,
    "RealisticSensors.LiDAR.Repeat.NoiseFollowsTheSeed", TestFlags)

bool FRSLiDARRepeatNoiseSeedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FBoxScene Scene(Fx.World);

    // Records sensor_config.json as the sensor emits it.
    RealisticSensorsTests::TScopedSink<RealisticSensorsTests::FConfigRecordingSink> Sink(TEXT("rs_test_lidar_repeat"));

    ULiDARSensor* Lidar = MakeLidar(Fx, RepeatTestDir(TEXT("Noise")), EScanMode::Rotating);
    Lidar->GetCommonSettings().Sinks = { Sink->GetSinkName(), FName(RS::FileSinkName) };
    Lidar->NoiseConfig.RangeNoiseSigma = 5.0f;    // cm
    Lidar->NoiseConfig.DropOffRate = 0.2f;
    Lidar->NoiseConfig.NoiseSeed = 777;
    static_cast<ISensorInterface*>(Lidar)->InitializeSensor();

    const FSessionFiles Quiet = [&]()
    {
        // The same scan with the noise model off: what the noisy sessions must differ from.
        const FLiDARNoiseConfig Noisy = Lidar->NoiseConfig;
        Lidar->NoiseConfig.RangeNoiseSigma = 0.0f;
        Lidar->NoiseConfig.DropOffRate = 0.0f;
        const FSessionFiles Files = RunSession(Lidar, 1.0);
        Lidar->NoiseConfig = Noisy;
        return Files;
    }();
    const FSessionFiles A = RunSession(Lidar, 1.0);
    const FSessionFiles B = RunSession(Lidar, 9.0);
    Lidar->NoiseConfig.NoiseSeed = 778;
    const FSessionFiles C = RunSession(Lidar, 1.0);

    TestTrue(FString::Printf(TEXT("precondition: the noise model changes the files (%d of %d frames)"),
        CountDifferingFrames(Quiet, A), FramesPerSession - 1), CountDifferingFrames(Quiet, A) == FramesPerSession - 1);
    if (A.bComplete && Quiet.bComplete)
    {
        const int32 QuietPoints = ParseCsv(Quiet.Csv[1]).Num();
        const int32 NoisyPoints = ParseCsv(A.Csv[1]).Num();
        TestTrue(FString::Printf(TEXT("precondition: the drop-off rate dropped points (%d of %d kept)"), NoisyPoints, QuietPoints),
            NoisyPoints < QuietPoints && NoisyPoints > QuietPoints / 2);
    }
    TestSessionsEqual(*this, TEXT("seed 777 twice"), A, B);
    TestEqual(TEXT("another seed writes other files, in every frame with points"), CountDifferingFrames(A, C), FramesPerSession - 1);

    // The seed in force is in the config: written at init and restated at each session start.
    const TArray<FString> Configs = Sink->ConfigsOf(*Lidar);
    TestTrue(TEXT("sensor_config.json was emitted"), Configs.Num() >= 2);
    if (Configs.Num() >= 2)
    {
        TestTrue(TEXT("the config at init carries noise_config.noise_seed 777"), Configs[0].Contains(TEXT("\"noise_seed\": 777")));
        TestTrue(TEXT("the last session's config carries noise_seed 778"), Configs.Last().Contains(TEXT("\"noise_seed\": 778")));
    }

    static_cast<ISensorInterface*>(Lidar)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*RepeatTestDir(TEXT("Noise")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// Noise is per ray: one hit more or less changes no other point
// ----------------------------------------------------------------------------
//
// One noise stream consumed hit by hit (one to three draws a point) made every later point's
// noise depend on every earlier ray's fate. Here the +Y box is removed between two sessions:
// the points on the other three boxes must be the very rows they were.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLiDARRepeatNoisePerRayTest,
    "RealisticSensors.LiDAR.Repeat.NoiseIsPerRay", TestFlags)

bool FRSLiDARRepeatNoisePerRayTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FBoxScene Scene(Fx.World);
    ULiDARSensor* Lidar = MakeLidar(Fx, RepeatTestDir(TEXT("PerRay")), EScanMode::Rotating);
    Lidar->NoiseConfig.RangeNoiseSigma = 5.0f;    // cm
    Lidar->NoiseConfig.DropOffRate = 0.2f;
    Lidar->NoiseConfig.DropOffIntensityLimit = 0.3f;
    Lidar->NoiseConfig.NoiseSeed = 777;
    static_cast<ISensorInterface*>(Lidar)->InitializeSensor();

    const FSessionFiles All = RunSession(Lidar, 1.0);
    Scene.Boxes[1]->DestroyComponent();           // the +Y box (class 20): its rays now return nothing
    const FSessionFiles Without = RunSession(Lidar, 1.0);
    if (!TestTrue(TEXT("both sessions wrote every file"), All.bComplete && Without.bComplete))
    {
        return false;
    }

    int32 OnRemovedBox = 0;
    for (int32 Frame = 1; Frame < FramesPerSession; ++Frame)
    {
        TArray<FString> Kept;      // the first session's rows that are NOT on the removed box
        for (const FCsvPoint& P : ParseCsv(All.Csv[Frame]))
        {
            if (P.ClassId == 20) { ++OnRemovedBox; } else { Kept.Add(P.RowWithoutInstanceId); }
        }
        TArray<FString> Now;
        int32 StillOnRemovedBox = 0;
        for (const FCsvPoint& P : ParseCsv(Without.Csv[Frame]))
        {
            StillOnRemovedBox += P.ClassId == 20 ? 1 : 0;
            Now.Add(P.RowWithoutInstanceId);
        }
        TestEqual(FString::Printf(TEXT("frame %d: precondition: nothing hits the removed box"), Frame), StillOnRemovedBox, 0);
        TestTrue(FString::Printf(TEXT("frame %d: precondition: other boxes are hit (%d points)"), Frame, Kept.Num()), Kept.Num() > 1000);
        if (TestEqual(FString::Printf(TEXT("frame %d: the same points survive on the other boxes"), Frame), Now.Num(), Kept.Num()))
        {
            int32 Differing = 0;
            for (int32 i = 0; i < Kept.Num(); ++i) { Differing += Kept[i] != Now[i] ? 1 : 0; }
            TestEqual(FString::Printf(TEXT("frame %d: ...each with the noisy values it had"), Frame), Differing, 0);
        }
    }
    TestTrue(FString::Printf(TEXT("precondition: the removed box had points (%d)"), OnRemovedBox), OnRemovedBox > 1000);

    static_cast<ISensorInterface*>(Lidar)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*RepeatTestDir(TEXT("PerRay")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// RangeNoiseSigma is the standard deviation of a Gaussian
// ----------------------------------------------------------------------------
//
// The range noise was drawn uniform in +-sigma: a standard deviation of 0.58 sigma and no
// error beyond one sigma. With range noise alone nothing is dropped, so a noisy session's rows
// are the quiet session's rays in the same order, and the range error is a difference per row.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLiDARRepeatGaussianRangeTest,
    "RealisticSensors.LiDAR.Repeat.RangeNoiseIsGaussian", TestFlags)

bool FRSLiDARRepeatGaussianRangeTest::RunTest(const FString& Parameters)
{
    constexpr double Sigma = 5.0;   // cm
    RealisticSensorsTests::FControllerFixture Fx;
    FBoxScene Scene(Fx.World);
    ULiDARSensor* Lidar = MakeLidar(Fx, RepeatTestDir(TEXT("Gaussian")), EScanMode::Rotating);
    static_cast<ISensorInterface*>(Lidar)->InitializeSensor();

    const FSessionFiles Quiet = RunSession(Lidar, 1.0);
    Lidar->NoiseConfig.RangeNoiseSigma = static_cast<float>(Sigma);
    const FSessionFiles Noisy = RunSession(Lidar, 1.0);
    if (!TestTrue(TEXT("both sessions wrote every file"), Quiet.bComplete && Noisy.bComplete))
    {
        return false;
    }

    double Sum = 0.0, SumSquares = 0.0;
    int32 N = 0, BeyondOneSigma = 0, BeyondTwoSigma = 0;
    for (int32 Frame = 1; Frame < FramesPerSession; ++Frame)
    {
        const TArray<FCsvPoint> Q = ParseCsv(Quiet.Csv[Frame]);
        const TArray<FCsvPoint> P = ParseCsv(Noisy.Csv[Frame]);
        if (!TestEqual(FString::Printf(TEXT("frame %d: range noise alone drops no point"), Frame), P.Num(), Q.Num()))
        {
            return false;
        }
        for (int32 i = 0; i < Q.Num(); ++i)
        {
            const double Error = P[i].RangeCm() - Q[i].RangeCm();
            Sum += Error;
            SumSquares += Error * Error;
            BeyondOneSigma += FMath::Abs(Error) > Sigma ? 1 : 0;
            BeyondTwoSigma += FMath::Abs(Error) > 2.0 * Sigma ? 1 : 0;
            ++N;
        }
    }
    if (!TestTrue(FString::Printf(TEXT("enough rays for the statistics (%d)"), N), N > 20000))
    {
        return false;
    }
    // Loose bounds for 20000+ samples: a Gaussian has 31.7 % beyond one sigma and 4.6 % beyond
    // two; the uniform draw this replaces had a standard deviation of 2.89 cm and none of either.
    const double Mean = Sum / N;
    const double StdDev = FMath::Sqrt(SumSquares / N - Mean * Mean);
    const double FracOne = static_cast<double>(BeyondOneSigma) / N;
    const double FracTwo = static_cast<double>(BeyondTwoSigma) / N;
    TestTrue(FString::Printf(TEXT("the range error has zero mean (%.3f cm)"), Mean), FMath::Abs(Mean) < 0.2);
    TestTrue(FString::Printf(TEXT("its standard deviation is RangeNoiseSigma (%.3f cm, sigma %.1f)"), StdDev, Sigma),
        StdDev > 0.93 * Sigma && StdDev < 1.07 * Sigma);
    TestTrue(FString::Printf(TEXT("about 31.7%% of the errors exceed one sigma (%.1f%%)"), 100.0 * FracOne), FracOne > 0.29 && FracOne < 0.345);
    TestTrue(FString::Printf(TEXT("about 4.6%% exceed two sigma (%.1f%%)"), 100.0 * FracTwo), FracTwo > 0.035 && FracTwo < 0.057);

    static_cast<ISensorInterface*>(Lidar)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*RepeatTestDir(TEXT("Gaussian")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// DropOffIntensityLimit works on its own
// ----------------------------------------------------------------------------
//
// The noise pass ran only when RangeNoiseSigma or DropOffRate was set, so a sensor that set
// only the intensity limit dropped nothing.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLiDARRepeatIntensityDropTest,
    "RealisticSensors.LiDAR.Repeat.IntensityDropOffAloneDrops", TestFlags)

bool FRSLiDARRepeatIntensityDropTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FBoxScene Scene(Fx.World);
    ULiDARSensor* Lidar = MakeLidar(Fx, RepeatTestDir(TEXT("IntensityDrop")), EScanMode::Rotating);
    static_cast<ISensorInterface*>(Lidar)->InitializeSensor();

    const FSessionFiles Quiet = RunSession(Lidar, 1.0);
    if (!TestTrue(TEXT("the quiet session wrote every file"), Quiet.bComplete))
    {
        return false;
    }
    // A limit inside the scene's own intensity range: the median of the quiet frame 1.
    TArray<double> Intensities;
    for (const FCsvPoint& P : ParseCsv(Quiet.Csv[1])) { Intensities.Add(P.Intensity); }
    Intensities.Sort();
    if (!TestTrue(TEXT("precondition: the quiet frame has points"), Intensities.Num() > 1000))
    {
        return false;
    }
    const float Limit = static_cast<float>(Intensities[Intensities.Num() / 2]);
    Lidar->NoiseConfig.DropOffIntensityLimit = Limit;        // the ONLY noise option set
    const FSessionFiles Limited = RunSession(Lidar, 1.0);
    if (!TestTrue(TEXT("the limited session wrote every file"), Limited.bComplete))
    {
        return false;
    }

    // The CSV prints intensity to 4 decimals: keep clear of the limit by more than that.
    constexpr double Margin = 0.001;
    for (int32 Frame = 1; Frame < FramesPerSession; ++Frame)
    {
        int32 QuietAbove = 0, QuietBelow = 0, LimitedAbove = 0, LimitedBelow = 0;
        for (const FCsvPoint& P : ParseCsv(Quiet.Csv[Frame]))
        {
            QuietAbove += P.Intensity > Limit + Margin ? 1 : 0;
            QuietBelow += P.Intensity < Limit - Margin ? 1 : 0;
        }
        for (const FCsvPoint& P : ParseCsv(Limited.Csv[Frame]))
        {
            LimitedAbove += P.Intensity > Limit + Margin ? 1 : 0;
            LimitedBelow += P.Intensity < Limit - Margin ? 1 : 0;
        }
        TestTrue(FString::Printf(TEXT("frame %d: precondition: points on both sides of the limit %.4f (%d above, %d below)"),
            Frame, Limit, QuietAbove, QuietBelow), QuietAbove > 500 && QuietBelow > 500);
        TestEqual(FString::Printf(TEXT("frame %d: every point above the limit stays"), Frame), LimitedAbove, QuietAbove);
        TestTrue(FString::Printf(TEXT("frame %d: points below the limit are thinned, not all dropped (%d of %d left)"),
            Frame, LimitedBelow, QuietBelow), LimitedBelow < QuietBelow && LimitedBelow > 0);
    }

    static_cast<ISensorInterface*>(Lidar)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*RepeatTestDir(TEXT("IntensityDrop")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// The slice-cap Warning is once per session
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLiDARRepeatSliceCapWarningTest,
    "RealisticSensors.LiDAR.Repeat.SliceCapWarnsOncePerSession", TestFlags)

bool FRSLiDARRepeatSliceCapWarningTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    ULiDARSensor* Lidar = MakeLidar(Fx, RepeatTestDir(TEXT("SliceCap")), EScanMode::Rotating);
    Lidar->Outputs.Reset();
    Lidar->GetCommonSettings().bExportFrameMetadata = false;
    Lidar->ScanConfig.PointsPerSecond = 1000;
    ISensorInterface* Sensor = Lidar;
    Sensor->InitializeSensor();

    // Two sessions, each with two intervals of 2 s (20 revolutions): one Warning a SESSION.
    AddExpectedMessagePlain(TEXT("exceeds one slice"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    for (const double Start : { 1.0, 20.0 })
    {
        Sensor->OnRecordingSessionStarted();
        TestTrue(TEXT("the first capture"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(0, Start, INDEX_NONE)));
        TestTrue(TEXT("a long interval"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(1, Start + 2.0, FSensorTimingInfo::WorldSecondsToNs(Start))));
        TestTrue(TEXT("and again"), Lidar->PerformCapture(FSensorTimingInfo::AtCapture(2, Start + 4.0, FSensorTimingInfo::WorldSecondsToNs(Start + 2.0))));
    }
    Sensor->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*RepeatTestDir(TEXT("SliceCap")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
