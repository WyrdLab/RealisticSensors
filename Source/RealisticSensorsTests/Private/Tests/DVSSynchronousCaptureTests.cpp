// The DVS sensor honours a synchronous capture, starts every session from a fresh generator,
// and names the frames its generator lost (RS ADR-0040, "what step 1 needs first").
//
// PURPOSE
// The DVS ignored FSensorTimingInfo::bSynchronous: its GPU generator reads back asynchronously,
// so a frame's events arrived two ticks after its capture and a Manual `capture` returned
// before the DVS had written anything for that frame. A synchronous capture now asks the
// generator to read THAT frame back on its blocking path and exports everything the generator
// holds before it returns. A frame the generator drops is counted under a named session_stats
// key instead of showing as `frames_unaccounted`.
//
//   DVS.Synchronous.CaptureDeliversItsFrame      a synchronous capture asks the generator for a
//                                                blocking readback and exports that frame (and
//                                                any earlier one still in flight, in order)
//                                                before it returns: metadata and event file are
//                                                on disk after the export flush. An asynchronous
//                                                capture is unchanged: it exports what has landed
//   DVS.Synchronous.FrameCanAskForBlockingReadback  the GPU generator's dispatch blocks when its
//                                                mode OR the frame asks (the pure rule)
//   DVS.Synchronous.SessionStartRestartsTheGenerator  a session start leaves the (real CPU)
//                                                generator on its first frame: no reference, no
//                                                refractory history, no batch of the previous
//                                                session — so a session's first frame carries no
//                                                events whatever the previous session saw
//   DVS.Synchronous.ResetRestartsTheTimestampStream  with Stochastic timestamps seeded Globally,
//                                                two sessions over the same frames place their
//                                                events at the same times (the real CPU
//                                                generator; its Reset re-seeds the stream)
//   DVS.Synchronous.GeneratorDropsAreNamed       frames the generator lost (no data) are
//                                                session_stats generator_frames_dropped_incomplete
//                                                (the never-written _overflow key is gone),
//                                                beside generator_request_limit; the readback
//                                                queues' own keys stay 0 and frames_unaccounted
//                                                stays 0
//   DVS.FrameState.ForgottenWithItsFrame         what a capture keeps for its frame until the
//                                                batch returns: the source RGB's file names are
//                                                dropped for a frame the generator LOST once it
//                                                holds no frame that old; its capture-time copy
//                                                (the camera, the optics) stays until the store's
//                                                capacity drops it; all of it goes at a session
//                                                start
//   DVS.FrameState.LateFrameKeepsItsState        ...but a frame that is only LATE — a later frame's
//                                                batch comes back first — keeps it: its metadata
//                                                still lists its source RGB, its visualization
//                                                record still carries its camera
//   DVS.Config.InitConfigIsWrittenWithTheGenerator
//                                                the sensor_config.json written at InitializeSensor
//                                                is written with the generator in place, so its
//                                                `generator_request_limit` is the generator's (it
//                                                was written before the generator existed: 0 for
//                                                a GPU generator whose limit is 4)
//   DVS.Stats.ExportedCountsWhatWasExported  GetDVSStats' TotalEventsExported and
//                                                TotalBatchesExported count every event and
//                                                non-empty batch handed to an event output, while
//                                                the generator exists and after it is gone (they
//                                                read 0 while it existed, and the last batch's
//                                                count after; testbed 2.1i)
//   DVS.Stats.ExportedCountsArePerSession        ...counted per session, as the generator's own
//                                                stats are (its Reset at a session start): a
//                                                sensor that stays initialized across two
//                                                sessions reports the second session's alone
//
// WHAT THESE DO NOT PROVE (there is no renderer under -nullrhi): the generator in the first and
// last test is a fake with the GPU generator's two-capture latency; the sensor is driven through
// ProcessCapturedData, the step UCameraSensorBase::PerformCapture runs after the scene capture.
// Left for a rendered run: a Manual `capture` of a DVS with the real GPU generator in Async mode
// returns with that frame's metadata, event file, visualization and source RGB on disk; and the
// GPU generator's first frame after a session start has no events.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.DVS.Synchronous; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestDvsGeneratorFakes.h"
#include "CameraSensors/DVS/DVSEventGenerator_CPU.h"
#include "CameraSensors/DVS/DVSEventGenerator_GPU.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorSink.h"
#include "Dom/JsonObject.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

/** UDVSSensor's and FDVSEventGenerator_CPU's automation fence (their friend). */
struct FRSDVSSensorTestAccess
{
    static void InstallGenerator(UDVSSensor* Dvs, IDVSEventGenerator* Generator)
    {
        Dvs->Generator = TUniquePtr<IDVSEventGenerator>(Generator);
        Dvs->RenderTarget = NewObject<UTextureRenderTarget2D>(Dvs);   // handed to the generator, never read here
        Dvs->PreviousRenderNs = INDEX_NONE;                          // as a freshly created generator leaves it
    }
    static int64 PreviousRenderNs(const UDVSSensor* Dvs) { return Dvs->PreviousRenderNs; }
    /** Drop the generator, as TeardownSensor does (the sensor was never initialized here). */
    static void RemoveGenerator(UDVSSensor* Dvs) { Dvs->Generator.Reset(); }
    /** The generator's in-flight limit; -1 when the sensor holds no generator. */
    static int32 GeneratorRequestLimit(const UDVSSensor* Dvs) { return Dvs->Generator ? Dvs->Generator->GetMaxRequestsInFlight() : -1; }
    static FReadbackRendezvous& Rendezvous(UDVSSensor* Dvs) { return Dvs->Pipeline.GetRendezvous(); }
    /** A new session's account, as the sensor itself starts one (session start, init, reroute). */
    static void ResetSessionStats(UDVSSensor* Dvs) { Dvs->ResetRendezvousSession(); }
    /** The `session_stats` object the sensor writes into sensor_config.json. */
    static TSharedRef<FJsonObject> SessionStats(const UDVSSensor* Dvs) { return Dvs->SessionStatsToJson(/*bFinal*/ true); }

    // The CPU generator's per-session state.
    static bool& IsFirstFrame(FDVSEventGenerator_CPU& Gen) { return Gen.bIsFirstFrame; }
    static const TArray<float>& Reference(const FDVSEventGenerator_CPU& Gen) { return Gen.ReferenceLogLum; }
    static const TArray<int64>& LastEventTimes(const FDVSEventGenerator_CPU& Gen) { return Gen.LastEventTimestamp; }
    static FDVSEventBatch ProcessPixels(FDVSEventGenerator_CPU& Gen, const TArray<FLinearColor>& Pixels, int64 Frame, int64 StartNs, int64 EndNs)
    {
        return Gen.ProcessPixels(Pixels, Frame, StartNs, EndNs, FTransform::Identity);
    }
    static void QueueCompleted(FDVSEventGenerator_CPU& Gen, const FDVSEventBatch& Batch) { Gen.CompletedBatches.Add(Batch); }
    /** Compute one frame as the queue does when its readback lands (with the generator's config). */
    static void ComputeCpuFrame(FDVSEventGenerator_CPU& Gen, const TArray<FLinearColor>& Pixels, int64 Frame, int64 StartNs, int64 EndNs)
    {
        FDVSEventGenerator_CPU::FQueuedFrame Q;
        Q.FrameNumber = Frame;
        Q.CaptureStartNs = StartNs;
        Q.CaptureEndNs = EndNs;
        Q.Config = Gen.Config;
        Gen.ComputeFrame(Q, Pixels);
    }
    /** Frame's source RGB given up for Reason, as LandSourceRgb leaves it (counted at the frame's export). */
    static void GiveUpSourceRgb(UDVSSensor* Dvs, int64 Frame, FReadbackRendezvous::ECompanion Reason)
    {
        Dvs->SourceRgbLostFrames.Add(Frame, Reason);
    }
    /** The session-end drain (DrainCapturedData), then the frame worker's flush, as OnRecordingSessionEnded runs
     *  them. */
    static void Drain(UDVSSensor* Dvs) { Dvs->DrainCapturedData(); Dvs->GetFramePipelineForTest().FlushFrameWorker(); }
    /** A batch held for its frame's source RGB, as ExportOrHoldBatch holds one. */
    static void HoldBatch(UDVSSensor* Dvs, int64 Frame)
    {
        FDVSEventBatch B;
        B.FrameNumber = Frame;
        Dvs->BatchesAwaitingSourceRgb.Add(B);
    }

    // What a capture keeps for its frame until the frame's batch returns, as sorted frame numbers.
    static void SetOpticalMode(UDVSSensor* Dvs) { Dvs->Config.InputMode = Dvs->AppliedInputMode = EDVSInputMode::Optical; }
    static void KeepSourceRgbFiles(UDVSSensor* Dvs, int64 Frame) { Dvs->PendingSourceRGBFilePaths.Add(Frame, { TEXT("rgb/x.png") }); }
    template <typename TValue>
    static FString Keys(const TMap<int64, TValue>& Map)
    {
        TArray<int64> Frames;
        Map.GetKeys(Frames);
        Frames.Sort();
        return FString::JoinBy(Frames, TEXT(","), [](int64 F) { return FString::Printf(TEXT("%lld"), F); });
    }
    /** The frames 0..31 whose capture-time DVS copy (CapturedDvsFrameSettings) holds a camera / optics. */
    template <typename TPredicate>
    static FString StoredFrames(const UDVSSensor* Dvs, TPredicate&& Has)
    {
        TArray<int64> Frames;
        for (int64 Frame = 0; Frame < 32; ++Frame)
        {
            if (const FDVSFrameSettings* Settings = Dvs->CapturedDvsFrameSettings.Find(Frame); Settings && Has(*Settings))
            {
                Frames.Add(Frame);
            }
        }
        return FString::JoinBy(Frames, TEXT(","), [](int64 F) { return FString::Printf(TEXT("%lld"), F); });
    }
    static FString PendingCameras(const UDVSSensor* Dvs) { return StoredFrames(Dvs, [](const FDVSFrameSettings& S) { return S.Camera.IsSet(); }); }
    static FString PendingOptics(const UDVSSensor* Dvs) { return StoredFrames(Dvs, [](const FDVSFrameSettings& S) { return S.Optics.IsSet(); }); }
    static FString PendingSourceRgb(const UDVSSensor* Dvs) { return Keys(Dvs->PendingSourceRGBFilePaths); }
};

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FString SyncTestDir(const TCHAR* Leaf)
    {
        return FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                               TEXT("RealisticSensorsTests"), TEXT("DVSSynchronous"), Leaf);
    }

    /**
     * A generator with the GPU generator's latency: a frame's batch can be POLLED only once two
     * later frames were submitted; FlushAllPending hands over everything, as the real flush does
     * after waiting for the GPU. It records what each ProcessFrame asked for, and can lose a frame
     * the way the real one does (counted in its stats, no batch).
     */
    class FLatentGenerator : public RealisticSensorsTests::FTestDvsGeneratorBase
    {
    public:
        static constexpr int32 LatencyFrames = 2;

        TArray<bool> BlockingAsked;          // ProcessFrame's bBlockingReadback, per call
        TArray<FDVSEventBatch> InFlight;     // oldest first
        int64 LastSubmitted = INDEX_NONE;
        int32 FlushAllCalls = 0;
        int32 ResetCount = 0;
        int32 RequestLimit = 4;              // GetMaxRequestsInFlight (the GPU generator's is 4)
        FDVSPipelineStats Stats;
        /** Whether the NEXT frame is lost (counted in its stats as failed, no batch). */
        int32 LoseNext = 0;

        virtual bool ProcessFrame(UTextureRenderTarget2D*, int64 FrameNumber, int64 CaptureStartNs, int64 CaptureEndNs,
            const FTransform& CaptureTransform, bool bBlockingReadback) override
        {
            BlockingAsked.Add(bBlockingReadback);
            LastSubmitted = FrameNumber;
            if (LoseNext != 0)
            {
                Stats.FailedBatches++;
                LoseNext = 0;
                return true;    // consumed: the real generator loses a frame after taking it
            }
            FDVSEventBatch& B = AddBatch(InFlight, FrameNumber, CaptureStartNs, CaptureEndNs, CaptureTransform, 4, 4);
            if (CaptureEndNs > CaptureStartNs)
            {
                B.Add(1, 1, (CaptureStartNs + CaptureEndNs) / 2, DVSPolarity::Positive);
            }
            return true;
        }
        virtual bool PollResults(FDVSEventBatch& OutBatch) override
        {
            if (InFlight.IsEmpty() || InFlight[0].FrameNumber + LatencyFrames > LastSubmitted) { return false; }
            OutBatch = InFlight[0];
            InFlight.RemoveAt(0);
            return true;
        }
        virtual bool HasPendingResults() const override
        {
            return !InFlight.IsEmpty() && InFlight[0].FrameNumber + LatencyFrames <= LastSubmitted;
        }
        virtual int32 GetPendingCount() const override { return InFlight.Num(); }
        virtual int64 GetOldestPendingFrame() const override { return OldestFrameOf(InFlight); }
        virtual void FlushAllPending(TArray<FDVSEventBatch>& OutBatches) override
        {
            ++FlushAllCalls;
            OutBatches = MoveTemp(InFlight);
            InFlight.Reset();
        }
        virtual void Reset() override { ++ResetCount; InFlight.Reset(); LastSubmitted = INDEX_NONE; Stats.Reset(); }
        virtual EDVSProcessingMode GetProcessingMode() const override { return EDVSProcessingMode::GPU; }
        virtual int32 GetTypicalLatencyFrames() const override { return LatencyFrames; }
        virtual int32 GetMaxRequestsInFlight() const override { return RequestLimit; }
        virtual FDVSPipelineStats GetStats() const override { return Stats; }
    };

    /** A Manual DVS that is NOT initialized (that would render), writing event CSVs under OutDir. */
    UDVSSensor* MakeDvs(RealisticSensorsTests::FControllerFixture& Fx, const FString& OutDir)
    {
        IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
        UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor);
        Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Dvs->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
        Dvs->Outputs.Reset();                           // no visualization, no source RGB (nothing is rendered)
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("events"), EDVSOutputType::EventsCSV));
        Dvs->bEnableVisualizationRT = false;
        Dvs->Config.bEnableDiagnosticLog = false;
        Fx.HostActor->AddInstanceComponent(Dvs);
        Dvs->RegisterComponent();
        return Dvs;
    }

    /** One capture as UCameraSensorBase::PerformCapture runs it for a DVS, after the scene
     *  capture: the session account's tick, the base's per-frame copy, then ProcessCapturedData; then the
     *  delivery of what it handed to the frame worker (a synchronous capture's own, an asynchronous one's at the
     *  next capture's start: made now, so the test reads it). */
    void Capture(UDVSSensor* Dvs, int64 Frame, double WorldSeconds, bool bSynchronous)
    {
        FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, WorldSeconds, INDEX_NONE);
        Timing.bSynchronous = bSynchronous;
        FRSDVSSensorTestAccess::Rendezvous(Dvs).BeginTick();
        Dvs->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);   // what PerformCapture records
        Dvs->ProcessCapturedData(Timing);
        Dvs->GetFramePipelineForTest().FlushFrameWorker();
    }

    bool OnDisk(const UDVSSensor* Dvs, const FString& Subfolder, int64 Frame, const TCHAR* Extension)
    {
        return IFileManager::Get().FileExists(*Dvs->GetExportPath(Subfolder, Frame, Extension));
    }

    /** The frames whose metadata is on disk, joined: "0,1,2". */
    FString MetadataFramesOnDisk(const UDVSSensor* Dvs, int32 UpTo)
    {
        TArray<FString> Frames;
        for (int32 Frame = 0; Frame <= UpTo; ++Frame)
        {
            if (OnDisk(Dvs, const_cast<UDVSSensor*>(Dvs)->GetCommonSettings().MetadataSubfolder, Frame, TEXT("json")))
            {
                Frames.Add(FString::FromInt(Frame));
            }
        }
        return FString::Join(Frames, TEXT(","));
    }

    /** `dvs_stats.pipeline_latency_frames` of a frame's metadata on disk; -999 when it is not there. */
    int32 LatencyOnDisk(const UDVSSensor* Dvs, int64 Frame)
    {
        FString Text;
        TSharedPtr<FJsonObject> Root;
        const TSharedPtr<FJsonObject>* DvsStats = nullptr;
        int32 Latency = -999;
        if (FFileHelper::LoadFileToString(Text, *Dvs->GetExportPath(const_cast<UDVSSensor*>(Dvs)->GetCommonSettings().MetadataSubfolder, Frame, TEXT("json")))
            && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) && Root.IsValid()
            && Root->TryGetObjectField(TEXT("dvs_stats"), DvsStats))
        {
            (*DvsStats)->TryGetNumberField(TEXT("pipeline_latency_frames"), Latency);
        }
        return Latency;
    }

    int64 Stat(UDVSSensor* Dvs, const TCHAR* Key)
    {
        double V = -999.0;
        return FRSDVSSensorTestAccess::SessionStats(Dvs)->TryGetNumberField(Key, V) ? static_cast<int64>(V) : -999;
    }
}

// ----------------------------------------------------------------------------
// A synchronous capture delivers its frame; an asynchronous one is unchanged
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSynchronousDeliversTest,
    "RealisticSensors.DVS.Synchronous.CaptureDeliversItsFrame", TestFlags)

bool FRSDVSSynchronousDeliversTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UDVSSensor* Dvs = MakeDvs(Fx, SyncTestDir(TEXT("Delivers")));
    FLatentGenerator* Gen = new FLatentGenerator();
    FRSDVSSensorTestAccess::InstallGenerator(Dvs, Gen);
    FRSDVSSensorTestAccess::ResetSessionStats(Dvs);

    // Two asynchronous captures: both frames stay in the generator (its two-capture latency).
    Capture(Dvs, 0, 1.0, /*bSynchronous*/ false);
    Capture(Dvs, 1, 1.25, /*bSynchronous*/ false);
    FSensorExportUtils::FlushPendingExports(5.0f);
    TestEqual(TEXT("asynchronous: nothing has landed yet, nothing is exported"), MetadataFramesOnDisk(Dvs, 3), FString());
    TestEqual(TEXT("asynchronous: the generator was not flushed"), Gen->FlushAllCalls, 0);

    // A synchronous capture: this frame — and the two still in flight — are out when it returns.
    Capture(Dvs, 2, 1.5, /*bSynchronous*/ true);
    TestEqual(TEXT("synchronous: nothing is left in the generator when the capture returns"), Gen->GetPendingCount(), 0);
    TestEqual(TEXT("synchronous: three frames were handed to export"), Stat(Dvs, TEXT("frames_exported")), (int64)3);
    FSensorExportUtils::FlushPendingExports(5.0f);      // the capture's flush (the caller's)
    TestEqual(TEXT("synchronous: every frame's metadata is on disk after the flush"), MetadataFramesOnDisk(Dvs, 3), FString(TEXT("0,1,2")));
    TestTrue(TEXT("synchronous: this frame's event file is on disk after the flush"), OnDisk(Dvs, TEXT("events"), 2, TEXT("csv")));
    TestTrue(TEXT("synchronous: an earlier in-flight frame's event file too"), OnDisk(Dvs, TEXT("events"), 1, TEXT("csv")));
    TestFalse(TEXT("frame 0 (the empty first window) has no event file"), OnDisk(Dvs, TEXT("events"), 0, TEXT("csv")));
    TestEqual(TEXT("the last batch exported is this capture's (frames go out in order)"), Dvs->GetLastBatch().FrameNumber, (int64)2);
    // Each frame's metadata says how many captures after its own it was handed over — the fake's
    // nominal latency is 2, which is NOT what a frame delivered inside its capture took.
    TestEqual(TEXT("synchronous: this frame's pipeline_latency_frames is 0 (delivered in its capture)"), LatencyOnDisk(Dvs, 2), 0);
    TestEqual(TEXT("...frame 1, flushed one capture after its own, says 1"), LatencyOnDisk(Dvs, 1), 1);
    TestEqual(TEXT("...frame 0, flushed two captures after its own, says 2"), LatencyOnDisk(Dvs, 0), 2);

    // The next asynchronous captures are in flight again; frame 3 lands two captures later.
    Capture(Dvs, 3, 1.75, /*bSynchronous*/ false);
    FSensorExportUtils::FlushPendingExports(5.0f);
    TestEqual(TEXT("asynchronous again: frame 3 is in flight"), MetadataFramesOnDisk(Dvs, 5), FString(TEXT("0,1,2")));
    TestEqual(TEXT("asynchronous again: no second flush"), Gen->FlushAllCalls, 1);
    Capture(Dvs, 4, 2.0, /*bSynchronous*/ false);
    Capture(Dvs, 5, 2.25, /*bSynchronous*/ false);
    FSensorExportUtils::FlushPendingExports(5.0f);
    TestEqual(TEXT("asynchronous: frame 3 is exported by the capture two after it"), MetadataFramesOnDisk(Dvs, 5), FString(TEXT("0,1,2,3")));
    TestEqual(TEXT("...and its pipeline_latency_frames says 2"), LatencyOnDisk(Dvs, 3), 2);

    if (TestEqual(TEXT("six frames were submitted"), Gen->BlockingAsked.Num(), 6))
    {
        TestFalse(TEXT("an asynchronous capture does not ask for a blocking readback"),
            Gen->BlockingAsked[0] || Gen->BlockingAsked[1] || Gen->BlockingAsked[3] || Gen->BlockingAsked[4] || Gen->BlockingAsked[5]);
        TestTrue(TEXT("a synchronous capture asks for a blocking readback of ITS frame"), Gen->BlockingAsked[2]);
    }
    TestEqual(TEXT("frames 4 and 5, still in flight, are the only frames not yet accounted for"), Stat(Dvs, TEXT("frames_unaccounted")), (int64)2);

    IFileManager::Get().DeleteDirectory(*SyncTestDir(TEXT("Delivers")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// The GPU generator's dispatch blocks when its mode OR the frame asks
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSynchronousDispatchRuleTest,
    "RealisticSensors.DVS.Synchronous.FrameCanAskForBlockingReadback", TestFlags)

bool FRSDVSSynchronousDispatchRuleTest::RunTest(const FString& Parameters)
{
    TestFalse(TEXT("Async mode, an asynchronous capture: no block"), FDVSEventGenerator_GPU::DispatchBlocks(false, false));
    TestTrue(TEXT("Async mode, a synchronous capture: THAT frame blocks, whatever the mode says"), FDVSEventGenerator_GPU::DispatchBlocks(false, true));
    TestTrue(TEXT("Blocking mode blocks every frame"), FDVSEventGenerator_GPU::DispatchBlocks(true, false));
    TestTrue(TEXT("Blocking mode, a synchronous capture"), FDVSEventGenerator_GPU::DispatchBlocks(true, true));
    return true;
}

// ----------------------------------------------------------------------------
// A session start leaves the generator on its first frame
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSynchronousSessionStartTest,
    "RealisticSensors.DVS.Synchronous.SessionStartRestartsTheGenerator", TestFlags)

bool FRSDVSSynchronousSessionStartTest::RunTest(const FString& Parameters)
{
    constexpr int32 W = 4, H = 4;
    RealisticSensorsTests::FControllerFixture Fx;
    UDVSSensor* Dvs = MakeDvs(Fx, SyncTestDir(TEXT("SessionStart")));
    Dvs->Outputs.Reset();
    Dvs->GetCommonSettings().bExportFrameMetadata = false;
    Dvs->GetCommonSettings().bExportConfigMetadata = false;

    FDVSEventGenerator_CPU* Gen = new FDVSEventGenerator_CPU();
    FDVSConfig Config;
    if (!TestTrue(TEXT("the CPU generator initializes"), Gen->Initialize(W, H, Config)))
    {
        delete Gen;
        return false;
    }
    FRSDVSSensorTestAccess::InstallGenerator(Dvs, Gen);

    // The previous session: past its reference frame, it saw a bright scene (events, a reference,
    // a refractory history) and its last batch is still in the generator.
    FRSDVSSensorTestAccess::IsFirstFrame(*Gen) = false;
    TArray<FLinearColor> Bright;
    Bright.Init(FLinearColor(20.f, 20.f, 20.f, 1.f), W * H);
    const FDVSEventBatch Previous = FRSDVSSensorTestAccess::ProcessPixels(*Gen, Bright, 5, 3000000000LL, 3250000000LL);
    FRSDVSSensorTestAccess::QueueCompleted(*Gen, Previous);
    auto AnyNonZero = [](const auto& Values) { for (const auto V : Values) { if (V != 0) { return true; } } return false; };
    TestTrue(FString::Printf(TEXT("precondition: the previous session produced events (%d)"), Previous.Num()), Previous.Num() > 0);
    TestTrue(TEXT("precondition: ...a brightness reference"), AnyNonZero(FRSDVSSensorTestAccess::Reference(*Gen)));
    TestTrue(TEXT("precondition: ...a refractory history"), AnyNonZero(FRSDVSSensorTestAccess::LastEventTimes(*Gen)));
    TestEqual(TEXT("precondition: ...and a batch still in the generator"), Gen->GetPendingCount(), 1);

    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionStarted();

    // First frame again: ProcessFrame only takes its reference from the render and answers an
    // empty batch (the bIsFirstFrame branch), whatever the previous session's last render was.
    TestTrue(TEXT("the generator is on its first frame again: this session's first frame emits no events"),
        FRSDVSSensorTestAccess::IsFirstFrame(*Gen));
    TestFalse(TEXT("no reference of the previous session is left"), AnyNonZero(FRSDVSSensorTestAccess::Reference(*Gen)));
    TestFalse(TEXT("no refractory history of the previous session is left"), AnyNonZero(FRSDVSSensorTestAccess::LastEventTimes(*Gen)));
    TestEqual(TEXT("the previous session's in-flight batch is not this session's to export"), Gen->GetPendingCount(), 0);
    TestEqual(TEXT("the event window has no start"), FRSDVSSensorTestAccess::PreviousRenderNs(Dvs), static_cast<int64>(INDEX_NONE));
    return true;
}

// ----------------------------------------------------------------------------
// Reset restarts the timestamp stream (TimestampSeeding = Global)
// ----------------------------------------------------------------------------
//
// With Global seeding one stream runs through all the frames of a session. Reset (every session
// start) did not re-seed it, so a second session's event times continued the first one's draws.
// Driven through ProcessPixels with synthetic frames: the CPU generator's own timestamp code.
// The GPU generator's Reset has the same line; it cannot run without an RHI.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSynchronousTimestampStreamTest,
    "RealisticSensors.DVS.Synchronous.ResetRestartsTheTimestampStream", TestFlags)

bool FRSDVSSynchronousTimestampStreamTest::RunTest(const FString& Parameters)
{
    constexpr int32 W = 8, H = 8;
    FDVSConfig Config;
    Config.TimestampMode = EDVSTimestampMode::Stochastic;
    Config.TimestampSeeding = EDVSTimestampSeeding::Global;
    Config.SigmaTimestamp = 0.3f;
    Config.TimestampSeed = 2468;
    Config.RefractoryPeriodNs = 0;

    // One session: two frames after the reference frame, a bright one and a dark one, so both
    // polarities fire. Returns every event of the session as "frame x y t polarity".
    auto RunSession = [W, H](FDVSEventGenerator_CPU& Gen) -> TArray<FString>
    {
        FRSDVSSensorTestAccess::IsFirstFrame(Gen) = false;   // past the reference frame (a real one needs a rendered target)
        TArray<FString> Events;
        const float Levels[] = { 20.f, 0.5f };
        for (int32 Frame = 0; Frame < UE_ARRAY_COUNT(Levels); ++Frame)
        {
            TArray<FLinearColor> Pixels;
            Pixels.Init(FLinearColor(Levels[Frame], Levels[Frame], Levels[Frame], 1.f), W * H);
            const int64 StartNs = 3000000000LL + Frame * 250000000LL;
            const FDVSEventBatch Batch = FRSDVSSensorTestAccess::ProcessPixels(Gen, Pixels, Frame + 1, StartNs, StartNs + 250000000LL);
            for (const FDVSEvent& E : Batch.Events)
            {
                Events.Add(FString::Printf(TEXT("%d %d %d %lld %d"), Frame, E.X, E.Y, E.TimestampNs, static_cast<int32>(E.Polarity)));
            }
        }
        return Events;
    };

    FDVSEventGenerator_CPU Gen;
    if (!TestTrue(TEXT("the CPU generator initializes"), Gen.Initialize(W, H, Config)))
    {
        return false;
    }
    const TArray<FString> First = RunSession(Gen);
    Gen.Reset();                                            // what a session start does
    const TArray<FString> Second = RunSession(Gen);

    // The jitter must be real, or equal sessions prove nothing: another seed gives other times.
    FDVSEventGenerator_CPU Other;
    FDVSConfig OtherConfig = Config;
    OtherConfig.TimestampSeed = 2469;
    Other.Initialize(W, H, OtherConfig);
    const TArray<FString> OtherSeed = RunSession(Other);

    TestTrue(FString::Printf(TEXT("precondition: the session has events (%d)"), First.Num()), First.Num() > 100);
    TestTrue(TEXT("precondition: the timestamps are jittered from the seed (another seed, other times)"),
        OtherSeed != First);
    if (TestEqual(TEXT("the second session has as many events"), Second.Num(), First.Num()))
    {
        int32 Differing = 0;
        for (int32 i = 0; i < First.Num(); ++i) { Differing += First[i] != Second[i] ? 1 : 0; }
        TestEqual(TEXT("...at the same times: the stream restarted with the session"), Differing, 0);
    }
    return true;
}

// ----------------------------------------------------------------------------
// Frames the generator lost are named in session_stats
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSynchronousDropsNamedTest,
    "RealisticSensors.DVS.Synchronous.GeneratorDropsAreNamed", TestFlags)

bool FRSDVSSynchronousDropsNamedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UDVSSensor* Dvs = MakeDvs(Fx, SyncTestDir(TEXT("Drops")));
    Dvs->Outputs.Reset();
    Dvs->GetCommonSettings().bExportFrameMetadata = false;
    Dvs->GetCommonSettings().bExportConfigMetadata = false;
    FLatentGenerator* Gen = new FLatentGenerator();
    FRSDVSSensorTestAccess::InstallGenerator(Dvs, Gen);
    FRSDVSSensorTestAccess::ResetSessionStats(Dvs);

    // Four captures: frames 1 and 2 fail, frames 0 and 3 are exported.
    Capture(Dvs, 0, 1.0, /*bSynchronous*/ true);
    Gen->LoseNext = 1;
    Capture(Dvs, 1, 1.25, /*bSynchronous*/ true);
    Gen->LoseNext = 1;
    Capture(Dvs, 2, 1.5, /*bSynchronous*/ true);
    Capture(Dvs, 3, 1.75, /*bSynchronous*/ true);

    TestEqual(TEXT("frames_captured"), Stat(Dvs, TEXT("frames_captured")), (int64)4);
    TestEqual(TEXT("frames_exported"), Stat(Dvs, TEXT("frames_exported")), (int64)2);
    TestEqual(TEXT("the generator's failed frames have its own key"), Stat(Dvs, TEXT("generator_frames_dropped_incomplete")), (int64)2);
    TestFalse(TEXT("the never-written overflow key is gone (testbed perf 3d step 7)"),
        FRSDVSSensorTestAccess::SessionStats(Dvs)->HasField(TEXT("generator_frames_dropped_overflow")));
    TestEqual(TEXT("the generator's in-flight limit is beside them"), Stat(Dvs, TEXT("generator_request_limit")), (int64)4);
    // The camera keys are about readback queues, which a DVS frame does not use.
    TestEqual(TEXT("no readback queue overflowed"), Stat(Dvs, TEXT("frames_dropped_overflow")), (int64)0);
    TestEqual(TEXT("no readback queue lost a required part"), Stat(Dvs, TEXT("frames_dropped_incomplete")), (int64)0);
    TestEqual(TEXT("nothing is unaccounted: the generator knew why"), Stat(Dvs, TEXT("frames_unaccounted")), (int64)0);
    TestTrue(TEXT("the session lost data"), FRSDVSSensorTestAccess::Rendezvous(Dvs).LostAnything());

    // A new session: the generator's counters restart with it (Reset), and so does the sensor's
    // record of what it has already reported — the first loss of the new session is counted.
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionStarted();
    FRSDVSSensorTestAccess::ResetSessionStats(Dvs);
    TestEqual(TEXT("precondition: the session start reset the generator"), Gen->ResetCount, 1);
    TestEqual(TEXT("second session: the first session's losses are not carried over"),
        Stat(Dvs, TEXT("generator_frames_dropped_incomplete")), (int64)0);
    Gen->LoseNext = 1;
    Capture(Dvs, 0, 5.0, /*bSynchronous*/ true);
    Capture(Dvs, 1, 5.25, /*bSynchronous*/ true);
    TestEqual(TEXT("second session: its own loss is counted"), Stat(Dvs, TEXT("generator_frames_dropped_incomplete")), (int64)1);
    TestEqual(TEXT("second session: nothing unaccounted"), Stat(Dvs, TEXT("frames_unaccounted")), (int64)0);
    return true;
}

// ----------------------------------------------------------------------------
// The config written at init is written with the generator in place
// ----------------------------------------------------------------------------

namespace
{
    /** For every sensor_config record of one DVS: the generator's in-flight limit AT THE MOMENT the
     *  record is emitted (-1: the sensor holds no generator) and the `generator_request_limit`
     *  the record carries (-999: absent). */
    class FGeneratorAtConfigSink : public ISensorSink
    {
    public:
        TWeakObjectPtr<UDVSSensor> Dvs;
        TArray<int32> GeneratorLimit;
        TArray<int32> WrittenLimit;

        virtual FName GetSinkName() const override { return FName(TEXT("rs_test_dvs_init_config")); }
        virtual bool Consume(const FSensorOutputRecord& Record) override
        {
            if (Record.FileStem == TEXT("sensor_config") && Dvs.IsValid() && Record.SensorName == Dvs->GetSensorName())
            {
                TSharedPtr<FJsonObject> Root;
                const TSharedPtr<FJsonObject>* SessionStats = nullptr;
                int32 Written = -999;
                if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Record.Payload->GetText()), Root) && Root.IsValid()
                    && Root->TryGetObjectField(TEXT("session_stats"), SessionStats))
                {
                    (*SessionStats)->TryGetNumberField(TEXT("generator_request_limit"), Written);
                }
                GeneratorLimit.Add(FRSDVSSensorTestAccess::GeneratorRequestLimit(Dvs.Get()));
                WrittenLimit.Add(Written);
            }
            return true;
        }
    };
}

// ----------------------------------------------------------------------------
// What a capture keeps for its frame goes when the frame can no longer come back
// ----------------------------------------------------------------------------
//
// A capture stores, by frame number, what the frame's batch needs when it returns captures later:
// its capture-time copy (FDVSFrameSettings: its camera, its optics in Optical mode, its outputs)
// and the names of the source RGB files written at the capture. Each was removed only by the
// export of THAT frame's batch — so a frame the generator lost left its entries behind for good,
// and a session start (the generator's Reset discards the batches in flight) left every in-flight
// frame's. A stale entry is not only a leak: the next session numbers its frames from 0 again, and
// a stale source-RGB list would be written into another frame's metadata. A lost frame's source
// RGB names go when the generator holds no frame that old any more
// (IDVSEventGenerator::GetOldestPendingFrame). Its capture-time copy is kept in a
// TCapturedFrameStore, which drops it by capacity instead (a lost frame's source RGB may still
// land after the generator gave it up, and is emitted with it; a recapture of its number replaces
// it, so it is never taken for another frame).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSFrameStateForgottenTest,
    "RealisticSensors.DVS.FrameState.ForgottenWithItsFrame", TestFlags)

bool FRSDVSFrameStateForgottenTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UDVSSensor* Dvs = MakeDvs(Fx, SyncTestDir(TEXT("FrameState")));
    FLatentGenerator* Gen = new FLatentGenerator();
    FRSDVSSensorTestAccess::InstallGenerator(Dvs, Gen);
    FRSDVSSensorTestAccess::SetOpticalMode(Dvs);   // optics are kept per frame in this mode only

    // One capture as PerformCapture hands it over: stamped with the camera of the moment.
    auto CaptureFrame = [Dvs](int64 Frame)
    {
        FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, INDEX_NONE);
        Timing.CameraIntrinsics = Dvs->DescribeCamera();
        FRSDVSSensorTestAccess::KeepSourceRgbFiles(Dvs, Frame);   // as a capture with a SourceRGB output does
        FRSDVSSensorTestAccess::Rendezvous(Dvs).BeginTick();
        Dvs->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);   // what PerformCapture records
        Dvs->ProcessCapturedData(Timing);
        Dvs->GetFramePipelineForTest().FlushFrameWorker();   // its delivery: the next capture's, made now (DVS on the frame worker)
    };
    auto Pending = [Dvs]()
    {
        return FString::Printf(TEXT("cameras %s | optics %s | rgb %s"), *FRSDVSSensorTestAccess::PendingCameras(Dvs),
            *FRSDVSSensorTestAccess::PendingOptics(Dvs), *FRSDVSSensorTestAccess::PendingSourceRgb(Dvs));
    };

    // Frame 0 is in flight; the generator LOSES frame 1 (it takes the frame and returns no batch).
    CaptureFrame(0);
    Gen->LoseNext = 1;
    CaptureFrame(1);
    TestEqual(TEXT("two captures, nothing back yet: both frames are kept"), Pending(),
        FString(TEXT("cameras 0,1 | optics 0,1 | rgb 0,1")));

    // The generator's latency is two captures: frame 2's capture hands frame 0 back. The oldest
    // frame the generator then holds is 2: frame 1 can never come, and what was kept for it goes.
    CaptureFrame(2);
    TestEqual(TEXT("frame 0's batch was exported (its copy taken) and the generator holds nothing older than 2: the lost 1's "
        "source RGB names are forgotten, its copy stays until the store's capacity drops it"),
        Pending(), FString(TEXT("cameras 1,2 | optics 1,2 | rgb 2")));

    // Frame 4's capture hands frame 2 back.
    CaptureFrame(3);
    CaptureFrame(4);
    TestEqual(TEXT("frame 2's batch was exported: 3 and 4 are still in the generator, and kept"), Pending(),
        FString(TEXT("cameras 1,3,4 | optics 1,3,4 | rgb 3,4")));

    // A session start discards the batches in flight (frames 3 and 4): nothing of them is kept.
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionStarted();
    TestEqual(TEXT("a session start forgets every frame of the previous session"), Pending(),
        FString(TEXT("cameras  | optics  | rgb ")));

    FSensorExportUtils::FlushPendingExports(10.0f);
    IFileManager::Get().DeleteDirectory(*SyncTestDir(TEXT("FrameState")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// A frame that is only LATE keeps what its capture stored
// ----------------------------------------------------------------------------
//
// Batches do not come back in frame order. The GPU generator queues an empty-window request (a
// second capture at the same world time) already ready, and hands a ready request back past an
// unready one before it: frame N + 1's batch is exported while frame N's readback is still in
// flight. Forgetting "every frame up to the one just exported" then deleted N's entries, and when
// N came back its metadata listed no source RGB and its visualization record carried no camera.
// The generator here returns frames in the order the test says.

namespace
{
    /** Holds every submitted frame until the test marks it ready; PollResults hands back the
     *  oldest READY one, past unready ones before it (FDVSEventGenerator_GPU::TakeOldestReady). */
    class FOutOfOrderGenerator : public RealisticSensorsTests::FTestDvsGeneratorBase
    {
    public:
        TArray<FDVSEventBatch> Held;    // in submission order
        TSet<int64> Ready;

        virtual bool ProcessFrame(UTextureRenderTarget2D*, int64 FrameNumber, int64 CaptureStartNs, int64 CaptureEndNs,
            const FTransform& CaptureTransform, bool) override
        {
            AddBatch(Held, FrameNumber, CaptureStartNs, CaptureEndNs, CaptureTransform, 4, 4);
            return true;
        }
        virtual bool PollResults(FDVSEventBatch& OutBatch) override
        {
            const int32 Index = Held.IndexOfByPredicate([this](const FDVSEventBatch& B) { return Ready.Contains(B.FrameNumber); });
            if (Index == INDEX_NONE) { return false; }
            OutBatch = Held[Index];
            Held.RemoveAt(Index);
            return true;
        }
        virtual bool HasPendingResults() const override
        {
            return Held.ContainsByPredicate([this](const FDVSEventBatch& B) { return Ready.Contains(B.FrameNumber); });
        }
        virtual int32 GetPendingCount() const override { return Held.Num(); }
        virtual int64 GetOldestPendingFrame() const override { return OldestFrameOf(Held); }
        virtual void FlushAllPending(TArray<FDVSEventBatch>& OutBatches) override { OutBatches = MoveTemp(Held); Held.Reset(); }
        virtual void Reset() override { Held.Reset(); Ready.Reset(); }
        virtual EDVSProcessingMode GetProcessingMode() const override { return EDVSProcessingMode::GPU; }
        virtual int32 GetTypicalLatencyFrames() const override { return 2; }
        virtual int32 GetMaxRequestsInFlight() const override { return 4; }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSFrameStateLateFrameTest,
    "RealisticSensors.DVS.FrameState.LateFrameKeepsItsState", TestFlags)

bool FRSDVSFrameStateLateFrameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FString OutDir = SyncTestDir(TEXT("LateFrame"));
    UDVSSensor* Dvs = MakeDvs(Fx, OutDir);
    FOutOfOrderGenerator* Gen = new FOutOfOrderGenerator();
    FRSDVSSensorTestAccess::InstallGenerator(Dvs, Gen);
    FRSDVSSensorTestAccess::SetOpticalMode(Dvs);

    auto CaptureFrame = [Dvs](int64 Frame, double WorldSeconds)
    {
        FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, WorldSeconds, INDEX_NONE);
        Timing.CameraIntrinsics = Dvs->DescribeCamera();
        FRSDVSSensorTestAccess::KeepSourceRgbFiles(Dvs, Frame);
        FRSDVSSensorTestAccess::Rendezvous(Dvs).BeginTick();
        Dvs->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);   // what PerformCapture records
        Dvs->ProcessCapturedData(Timing);
        Dvs->GetFramePipelineForTest().FlushFrameWorker();   // its delivery: the next capture's, made now (DVS on the frame worker)
    };
    auto Pending = [Dvs]()
    {
        return FString::Printf(TEXT("cameras %s | optics %s | rgb %s"), *FRSDVSSensorTestAccess::PendingCameras(Dvs),
            *FRSDVSSensorTestAccess::PendingOptics(Dvs), *FRSDVSSensorTestAccess::PendingSourceRgb(Dvs));
    };
    auto MetadataListsItsSourceRgb = [Dvs](int64 Frame)
    {
        FSensorExportUtils::FlushPendingExports(10.0f);
        FString Text;
        return FFileHelper::LoadFileToString(Text, *Dvs->GetExportPath(Dvs->GetCommonSettings().MetadataSubfolder, Frame, TEXT("json")))
            && Text.Contains(TEXT("rgb/x.png"));
    };

    // Frame 5 is in flight. Frame 6 is a second capture at the same world time (an empty window),
    // ready at once: its batch comes back FIRST.
    CaptureFrame(5, 2.0);
    Gen->Ready.Add(6);
    CaptureFrame(6, 2.0);
    TestTrue(TEXT("frame 6 came back and was exported before frame 5"), MetadataListsItsSourceRgb(6));
    TestEqual(TEXT("frame 5 is only late — still in the generator: what its capture stored is kept"), Pending(),
        FString(TEXT("cameras 5 | optics 5 | rgb 5")));

    // Frame 5's readback lands; the next capture hands it back.
    Gen->Ready.Add(5);
    CaptureFrame(7, 2.1);
    TestTrue(TEXT("frame 5's metadata lists its source RGB"), MetadataListsItsSourceRgb(5));
    TestEqual(TEXT("frame 5 is forgotten now that it came back; frame 7 is in flight"), Pending(),
        FString(TEXT("cameras 7 | optics 7 | rgb 7")));

    FSensorExportUtils::FlushPendingExports(10.0f);
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSInitConfigGeneratorTest,
    "RealisticSensors.DVS.Config.InitConfigIsWrittenWithTheGenerator", TestFlags)

bool FRSDVSInitConfigGeneratorTest::RunTest(const FString& Parameters)
{
    // NOTE: under -nullrhi the generator is the CPU one, whose limit is 0 — the number a config
    // written with NO generator carries too. So the test does not read the number alone: it asks,
    // as each config is emitted, whether the sensor holds its generator, and that the limit
    // written is that generator's own.
    RealisticSensorsTests::FControllerFixture Fx;
    TSharedRef<FGeneratorAtConfigSink, ESPMode::ThreadSafe> Sink = MakeShared<FGeneratorAtConfigSink, ESPMode::ThreadSafe>();
    const FName SinkName = Sink->GetSinkName();
    FSensorSinkRegistry::Get().Register(SinkName, [Sink]() -> FSensorSinkRef { return Sink; });
    Fx.Controller->Sinks = { SinkName };
    Fx.Controller->OutputPath = SyncTestDir(TEXT("InitConfig"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;

    UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor);
    Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Dvs->GetCommonSettings().bExportConfigMetadata = true;
    Dvs->Outputs.Reset();                                   // nothing is rendered or written but the config
    Dvs->bEnableVisualizationRT = false;
    Dvs->Config.bEnableDiagnosticLog = false;
    Dvs->Config.ProcessingMode = EDVSProcessingMode::CPU;   // no GPU under -nullrhi
    Sink->Dvs = Dvs;
    Fx.HostActor->AddInstanceComponent(Dvs);
    Dvs->RegisterComponent();
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Dvs));

    Fx.Controller->StartCapturing();          // initializes the sensor (config), then opens the session (config)
    Fx.Controller->StopCapturing();
    FSensorSinkRegistry::Get().Unregister(SinkName);

    if (TestTrue(TEXT("the sensor emitted its config at init and at session start"), Sink->GeneratorLimit.Num() >= 2))
    {
        TestTrue(TEXT("the config written AT INIT was emitted with the generator in place"), Sink->GeneratorLimit[0] >= 0);
        for (int32 i = 0; i < Sink->GeneratorLimit.Num(); ++i)
        {
            TestEqual(FString::Printf(TEXT("config %d: generator_request_limit is the generator's own limit"), i),
                Sink->WrittenLimit[i], Sink->GeneratorLimit[i]);
        }
    }
    return true;
}


// ----------------------------------------------------------------------------
// GetDVSStats counts what was exported
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSStatsExportedCountsTest,
    "RealisticSensors.DVS.Stats.ExportedCountsWhatWasExported", TestFlags)

bool FRSDVSStatsExportedCountsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UDVSSensor* Dvs = MakeDvs(Fx, SyncTestDir(TEXT("Stats")));
    FLatentGenerator* Gen = new FLatentGenerator();
    FRSDVSSensorTestAccess::InstallGenerator(Dvs, Gen);
    FRSDVSSensorTestAccess::ResetSessionStats(Dvs);

    // Frame 0 is the empty first window; frames 1..3 carry one event each. The synchronous
    // capture of frame 3 exports all four.
    Capture(Dvs, 0, 1.0, /*bSynchronous*/ false);
    Capture(Dvs, 1, 1.25, /*bSynchronous*/ false);
    Capture(Dvs, 2, 1.5, /*bSynchronous*/ false);
    Capture(Dvs, 3, 1.75, /*bSynchronous*/ true);
    FSensorExportUtils::FlushPendingExports(5.0f);
    TestEqual(TEXT("precondition: the four frames were handed to export"), Stat(Dvs, TEXT("frames_exported")), (int64)4);

    FDVSPipelineStats Stats = Dvs->GetDVSStats();
    TestEqual(TEXT("with the generator: three events were exported"), Stats.TotalEventsExported, (int64)3);
    TestEqual(TEXT("with the generator: in three batches (the empty one is not counted)"), Stats.TotalBatchesExported, 3);

    FRSDVSSensorTestAccess::RemoveGenerator(Dvs);
    Stats = Dvs->GetDVSStats();
    TestEqual(TEXT("after the generator: still three events"), Stats.TotalEventsExported, (int64)3);
    TestEqual(TEXT("after the generator: still three batches"), Stats.TotalBatchesExported, 3);

    IFileManager::Get().DeleteDirectory(*SyncTestDir(TEXT("Stats")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSStatsPerSessionTest,
    "RealisticSensors.DVS.Stats.ExportedCountsArePerSession", TestFlags)

bool FRSDVSStatsPerSessionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UDVSSensor* Dvs = MakeDvs(Fx, SyncTestDir(TEXT("StatsPerSession")));
    FLatentGenerator* Gen = new FLatentGenerator();
    FRSDVSSensorTestAccess::InstallGenerator(Dvs, Gen);
    FRSDVSSensorTestAccess::ResetSessionStats(Dvs);

    // Session 1: frames 1..3 carry an event each (frame 0 is the empty first window).
    Capture(Dvs, 0, 1.0, /*bSynchronous*/ false);
    Capture(Dvs, 1, 1.25, /*bSynchronous*/ false);
    Capture(Dvs, 2, 1.5, /*bSynchronous*/ false);
    Capture(Dvs, 3, 1.75, /*bSynchronous*/ true);
    TestEqual(TEXT("precondition: session 1 exported three events"), Dvs->GetDVSStats().TotalEventsExported, (int64)3);

    // Session 2 on the same, still-initialized sensor: frames 1..2 carry an event each.
    static_cast<ISensorInterface*>(Dvs)->OnRecordingSessionStarted();
    TestEqual(TEXT("precondition: the session start reset the generator"), Gen->ResetCount, 1);
    TestEqual(TEXT("a session start zeroes the exported events, as the generator's stats"), Dvs->GetDVSStats().TotalEventsExported, (int64)0);
    Capture(Dvs, 0, 3.0, /*bSynchronous*/ false);
    Capture(Dvs, 1, 3.25, /*bSynchronous*/ false);
    Capture(Dvs, 2, 3.5, /*bSynchronous*/ true);
    FSensorExportUtils::FlushPendingExports(5.0f);
    const FDVSPipelineStats Stats = Dvs->GetDVSStats();
    TestEqual(TEXT("session 2: two events, the second session's alone"), Stats.TotalEventsExported, (int64)2);
    TestEqual(TEXT("session 2: in two batches"), Stats.TotalBatchesExported, 2);

    IFileManager::Get().DeleteDirectory(*SyncTestDir(TEXT("StatsPerSession")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// Perf fix 2 review: a lost CPU frame, and frames discarded unexported
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSCpuLostFrameWindowTest,
    "RealisticSensors.DVS.CpuQueue.LostFrameWidensTheNextWindow", TestFlags)

bool FRSDVSCpuLostFrameWindowTest::RunTest(const FString& Parameters)
{
    // With Async readback the CPU generator computes a frame when its readback lands; the sensor has moved its window
    // start already. A frame whose readback is lost leaves the reference at the frame before it, so the next frame's
    // events encode the change since THAT frame and are placed from its end, not squeezed into the next frame's own window.
    constexpr int32 W = 4, H = 4;
    FDVSEventGenerator_CPU Gen;
    FDVSConfig Config;
    Config.RefractoryPeriodNs = 0;
    if (!TestTrue(TEXT("the CPU generator initializes"), Gen.Initialize(W, H, Config)))
    {
        return false;
    }
    TArray<FLinearColor> Dim, Bright, Brighter;
    Dim.Init(FLinearColor(0.5f, 0.5f, 0.5f, 1.f), W * H);
    Bright.Init(FLinearColor(20.f, 20.f, 20.f, 1.f), W * H);
    Brighter.Init(FLinearColor(400.f, 400.f, 400.f, 1.f), W * H);
    const int64 T0 = 1000000000LL, T1 = 1100000000LL, T2 = 1200000000LL, T3 = 1300000000LL, T4 = 1400000000LL;

    FRSDVSSensorTestAccess::ComputeCpuFrame(Gen, Dim, 0, T0, T0);        // the reference
    FRSDVSSensorTestAccess::ComputeCpuFrame(Gen, Bright, 1, T0, T1);     // computed: window [T0, T1]
    // frame 2, window [T1, T2], is lost: its readback never landed
    FRSDVSSensorTestAccess::ComputeCpuFrame(Gen, Brighter, 3, T2, T3);   // its window starts at T2 ...
    FRSDVSSensorTestAccess::ComputeCpuFrame(Gen, Bright, 4, T3, T4);     // ... and the next is back to its own

    TMap<int64, FDVSEventBatch> Got;
    FDVSEventBatch B;
    while (Gen.PollResults(B)) { Got.Add(B.FrameNumber, B); }
    if (!TestEqual(TEXT("four batches"), Got.Num(), 4)) { return false; }
    TestEqual(TEXT("frame 1 keeps its own window start"), Got[1].CaptureStartNs, T0);
    TestEqual(TEXT("frame 3 (after a lost frame) is placed from the last computed frame's end"), Got[3].CaptureStartNs, T1);
    TestEqual(TEXT("...and ends at its own render"), Got[3].CaptureEndNs, T3);
    TestTrue(FString::Printf(TEXT("frame 3 has events (%d)"), Got[3].Num()), Got[3].Num() > 0);
    bool bInWindow = true;
    for (const FDVSEvent& E : Got[3].Events) { bInWindow &= E.TimestampNs >= T1 && E.TimestampNs <= T3; }
    TestTrue(TEXT("...all of them inside [T1, T3]"), bInWindow);
    TestEqual(TEXT("frame 4 is back to its own window start"), Got[4].CaptureStartNs, T3);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSBacklogPolicyDvsEventsAcrossDropTest,
    "RealisticSensors.BacklogPolicy.DvsEventsAcrossADroppedFrame", TestFlags)

bool FRSBacklogPolicyDvsEventsAcrossDropTest::RunTest(const FString& Parameters)
{
    // A frame the session's backlog policy "drop" leaves out never reaches the generator (UDVSSensor::
    // ProcessCapturedData): the next frame is computed against the last frame it took, over the window from that
    // frame's render (RealisticSensors.BacklogPolicy.Drop.DvsGeneratorFull holds the window). With the real CPU
    // generator: what is GUARANTEED is that no time window is lost: the events across the gap are the change from the
    // last frame the generator took (its reference), inside the widened window. The stream after the gap is the no-drop
    // stream's ONLY under the condition below (this test's pixels meet it), up to float rounding of the reference. The COUNT
    // over the pair equals the no-drop reference's for a per-pixel monotonic change with no refractory suppression
    // and no cap reached (10 events per pixel per frame, MaxEventsPerFrame): the reference moves by whole thresholds and
    // keeps the remainder, so floor(a / C) + floor((a mod C + b) / C) = floor((a + b) / C); the timestamps must not be a
    // Global stochastic stream (its draws fall on other events). A pixel that goes up and back down inside the gap
    // loses those events and leaves another reference, as a slower capture would; refractory times differ after it too.
    constexpr int32 W = 4, H = 4;
    FDVSConfig Config;
    Config.RefractoryPeriodNs = 0;
    FDVSEventGenerator_CPU Reference, Dropped;
    if (!TestTrue(TEXT("the CPU generators initialize"), Reference.Initialize(W, H, Config) && Dropped.Initialize(W, H, Config)))
    {
        return false;
    }
    // Per pixel a monotonic change: even pixels brighten, odd ones dim, by a different amount each.
    auto Frame = [](float Step)
    {
        TArray<FLinearColor> Out;
        Out.SetNumUninitialized(W * H);
        for (int32 i = 0; i < W * H; ++i)
        {
            const float Base = 0.4f + 0.05f * static_cast<float>(i);
            const float Ratio = FMath::Pow(1.0f + 0.11f * static_cast<float>(1 + i % 5), Step);
            const float L = (i % 2 == 0) ? Base * Ratio : Base / Ratio;
            Out[i] = FLinearColor(L, L, L, 1.0f);
        }
        return Out;
    };
    const int64 T0 = 1000000000LL, T1 = 1100000000LL, T2 = 1200000000LL, T3 = 1300000000LL;

    FRSDVSSensorTestAccess::ComputeCpuFrame(Reference, Frame(0.0f), 0, T0, T0);
    FRSDVSSensorTestAccess::ComputeCpuFrame(Reference, Frame(1.0f), 1, T0, T1);
    FRSDVSSensorTestAccess::ComputeCpuFrame(Reference, Frame(2.3f), 2, T1, T2);
    FRSDVSSensorTestAccess::ComputeCpuFrame(Reference, Frame(3.1f), 3, T2, T3);
    // Frame 1 dropped: frame 2's window starts at frame 0's render.
    FRSDVSSensorTestAccess::ComputeCpuFrame(Dropped, Frame(0.0f), 0, T0, T0);
    FRSDVSSensorTestAccess::ComputeCpuFrame(Dropped, Frame(2.3f), 2, T0, T2);
    FRSDVSSensorTestAccess::ComputeCpuFrame(Dropped, Frame(3.1f), 3, T2, T3);

    TMap<int64, FDVSEventBatch> Ref, Got;
    FDVSEventBatch B;
    while (Reference.PollResults(B)) { Ref.Add(B.FrameNumber, B); }
    while (Dropped.PollResults(B)) { Got.Add(B.FrameNumber, B); }
    if (!TestTrue(TEXT("every batch came back"), Ref.Num() == 4 && Got.Num() == 3)) { return false; }
    TestTrue(FString::Printf(TEXT("the pair has events (%d)"), Ref[1].Num() + Ref[2].Num()), Ref[1].Num() + Ref[2].Num() > 0);
    TestEqual(TEXT("frame 2's events across the dropped frame equal the no-drop pair's count"), Got[2].Num(), Ref[1].Num() + Ref[2].Num());
    TestEqual(TEXT("...positive"), Got[2].CountPositive(), Ref[1].CountPositive() + Ref[2].CountPositive());
    TestEqual(TEXT("...negative"), Got[2].CountNegative(), Ref[1].CountNegative() + Ref[2].CountNegative());
    bool bInWindow = true;
    for (const FDVSEvent& E : Got[2].Events) { bInWindow &= E.TimestampNs >= T0 && E.TimestampNs <= T2; }
    TestTrue(TEXT("...all inside the widened window [frame 0's render, frame 2's]"), bInWindow);
    TestEqual(TEXT("monotonic pixels: the frame after the gap is the no-drop stream's (the same reference)"), Got[3].Num(), Ref[3].Num());
    // The same reference, up to the float rounding of one sum of thresholds against two.
    const TArray<float>& RefA = FRSDVSSensorTestAccess::Reference(Reference);
    const TArray<float>& RefB = FRSDVSSensorTestAccess::Reference(Dropped);
    bool bSameReference = RefA.Num() == RefB.Num();
    for (int32 i = 0; bSameReference && i < RefA.Num(); ++i) { bSameReference = FMath::Abs(RefA[i] - RefB[i]) < 1e-5f; }
    TestTrue(TEXT("...the same brightness reference"), bSameReference);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSDiscardedFramesCountedTest,
    "RealisticSensors.DVS.Synchronous.DiscardedFramesAreCounted", TestFlags)

bool FRSDVSDiscardedFramesCountedTest::RunTest(const FString& Parameters)
{
    // Frames whose events were made but not exported — held for their source RGB, or still in the generator — when the
    // generator is flushed (a mode change, teardown) are lost, and counted as the generator's other losses are.
    AddExpectedMessagePlain(TEXT("discarded 3 frame(s) whose events were not exported"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    UDVSSensor* Dvs = MakeDvs(Fx, SyncTestDir(TEXT("Discarded")));
    FLatentGenerator* Gen = new FLatentGenerator();
    FRSDVSSensorTestAccess::InstallGenerator(Dvs, Gen);
    FRSDVSSensorTestAccess::ResetSessionStats(Dvs);
    FRSDVSSensorTestAccess::HoldBatch(Dvs, 7);
    FRSDVSSensorTestAccess::HoldBatch(Dvs, 8);
    FDVSEventBatch& Ready = Gen->InFlight.AddDefaulted_GetRef();   // one more, finished, in the generator
    Ready.FrameNumber = 9;
    Gen->LastSubmitted = 20;                                       // far enough ahead for the fake to hand it over
    TestEqual(TEXT("precondition: nothing counted yet"), Stat(Dvs, TEXT("generator_frames_dropped_incomplete")), (int64)0);

    Dvs->FlushPendingEvents();
    TestEqual(TEXT("the two held batches and the generator's one are counted as lost"),
        Stat(Dvs, TEXT("generator_frames_dropped_incomplete")), (int64)3);
    FRSDVSSensorTestAccess::RemoveGenerator(Dvs);
    IFileManager::Get().DeleteDirectory(*SyncTestDir(TEXT("Discarded")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSourceRgbLossCountedOnceTest,
    "RealisticSensors.DVS.Synchronous.SourceRgbLossCountedOnceAtExport", TestFlags)

bool FRSDVSSourceRgbLossCountedOnceTest::RunTest(const FString& Parameters)
{
    // The session end of a stalled GPU: the drain gives up the source RGB of the last frames (LandSourceRgb's bounded
    // wait), then the generator's flush gives up the same frames' readbacks. A frame is counted in exactly one bucket:
    // exported without its source RGB -> channels.source_rgb; never exported -> generator_frames_dropped_incomplete.
    // The channel is written whatever the outputs say once a loss was counted, and the session reports LOST DATA.
    RealisticSensorsTests::FControllerFixture Fx;
    UDVSSensor* Dvs = MakeDvs(Fx, SyncTestDir(TEXT("RgbLossOnce")));   // no SourceRGB output: the channel comes from the loss
    FLatentGenerator* Gen = new FLatentGenerator();
    FRSDVSSensorTestAccess::InstallGenerator(Dvs, Gen);
    FRSDVSSensorTestAccess::ResetSessionStats(Dvs);

    Capture(Dvs, 0, 1.0, /*bSynchronous*/ false);
    Capture(Dvs, 1, 1.25, /*bSynchronous*/ false);
    Capture(Dvs, 2, 1.5, /*bSynchronous*/ false);
    Gen->LoseNext = 2;                                  // frame 3's readback is never had: a FailedBatches loss
    Capture(Dvs, 3, 1.75, /*bSynchronous*/ false);
    FRSDVSSensorTestAccess::GiveUpSourceRgb(Dvs, 2, FReadbackRendezvous::ECompanion::TimedOut);
    FRSDVSSensorTestAccess::GiveUpSourceRgb(Dvs, 3, FReadbackRendezvous::ECompanion::TimedOut);
    FRSDVSSensorTestAccess::Drain(Dvs);
    FSensorExportUtils::FlushPendingExports(5.0f);

    TestEqual(TEXT("frame 2 (exported without its source RGB) and not frame 3"), MetadataFramesOnDisk(Dvs, 3), FString(TEXT("0,1,2")));
    TestEqual(TEXT("frame 3, never exported, is the generator's loss"), Stat(Dvs, TEXT("generator_frames_dropped_incomplete")), (int64)1);
    const TSharedRef<FJsonObject> SessionStats = FRSDVSSensorTestAccess::SessionStats(Dvs);   // held: the pointers below are into it
    const TSharedPtr<FJsonObject>* Channels = nullptr;
    const TSharedPtr<FJsonObject>* Rgb = nullptr;
    if (TestTrue(TEXT("channels.source_rgb is written once a loss was counted"),
            SessionStats->TryGetObjectField(TEXT("channels"), Channels)
            && (*Channels)->TryGetObjectField(TEXT("source_rgb"), Rgb)))
    {
        TestEqual(TEXT("exported_without: frame 2 only"), static_cast<int32>((*Rgb)->GetNumberField(TEXT("exported_without"))), 1);
        TestEqual(TEXT("timed_out: frame 2 only"), static_cast<int32>((*Rgb)->GetNumberField(TEXT("timed_out"))), 1);
    }
    TestTrue(TEXT("the session's account says it lost data"), FRSDVSSensorTestAccess::Rendezvous(Dvs).LostAnything());
    TestTrue(TEXT("...and its summary names the channel"), FRSDVSSensorTestAccess::Rendezvous(Dvs).SummaryLine().Contains(TEXT("source_rgb: without 1")));
    FRSDVSSensorTestAccess::RemoveGenerator(Dvs);
    IFileManager::Get().DeleteDirectory(*SyncTestDir(TEXT("RgbLossOnce")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
