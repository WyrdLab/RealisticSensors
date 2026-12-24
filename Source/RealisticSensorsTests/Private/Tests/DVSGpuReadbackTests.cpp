// The GPU DVS generator hands each sensor ITS OWN frame's events: the real generator, read back
// on a real RHI, with several GPU DVS sensors in one world.
//
//   DVS.GpuReadback.EachSensorItsOwnFrame.Blocking   three GPU DVS sensors (Blocking readback),
//                                                    each fed its own known luminance steps, each
//                                                    capture synchronous: every sensor's batch for
//                                                    frame N holds exactly its own frame-N response
//                                                    (event count, every pixel's count, polarity)
//   DVS.GpuReadback.EachSensorItsOwnFrame.Async      ...the same with Async readback (a synchronous
//                                                    capture still reads its frame back blocking:
//                                                    the path a Manual session with an Async DVS
//                                                    takes)
//   DVS.GpuReadback.EachSensorItsOwnFrame.AsyncCapture  three GPU DVS sensors (Async readback),
//                                                    captured ASYNCHRONOUSLY: no capture waits for
//                                                    the GPU (the render commands are flushed
//                                                    between frames, as a frame end does), the
//                                                    batches come back through the captures'
//                                                    non-blocking poll and the session end's flush,
//                                                    and each frame's event file — matched by frame
//                                                    number — holds its own response
//   DVS.GpuReadback.EachSensorItsOwnFrame.CpuControl ...the same three sensors on the CPU generator:
//                                                    the stimulus and the expected responses are
//                                                    right, so a GPU failure is the GPU path's
// Each GPU test asserts the sensor's generator IS the GPU one, so a CPU fallback cannot pass it.
//
//   DVS.GpuReadback.OutputPin.GpuGenerator / .CpuGenerator   one DVS sensor of that generator fed a MOVING
//                                                    per-pixel HDR pattern (written into its render target),
//                                                    run four ways: Async and Blocking readback, each with
//                                                    synchronous and asynchronous captures. Every frame's
//                                                    event file (pixel, polarity, timestamp), source-RGB
//                                                    image and event visualization must equal the CRC32 the
//                                                    code before perf fix 2 wrote (pinned below), in all
//                                                    four ways; every frame must have each, and its metadata
//                                                    must list its own source RGB. An equivalence pin, not a
//                                                    claim that the values are right.
//
// PURPOSE
// The GPU generator's readback copy was enqueued OUTSIDE its render graph, after Execute, from the
// extracted output buffer. Measured: a readback could then deliver the previous dispatch's events —
// the sensor's own previous frame or another GPU DVS sensor's — or none (here, on today's code
// before the fix: every capture held the dispatch before it; and on the real capture path,
// S12_Radiometry). Not every flow showed it: the six_sensors golden, recorded with the GPU generator
// on that code, read right. With r.RDG.Debug.FlushGPU 1, or the copy as a pass in the graph, every
// response lands right. The mechanism is unconfirmed (DVSEventGenerator_GPU.cpp's NOTE at the copy).
// DVS.Synchronous.CaptureDeliversItsFrame drives a FAKE generator, so it never saw this.
//
// HOW THE STIMULUS IS MADE
// Each sensor's own render target is cleared to a grey level, then the sensor's real capture step
// (ProcessCapturedData, as UCameraSensorBase::PerformCapture runs it after the scene capture) runs
// as a synchronous capture. Thresholds 0.2, no mismatch, no refractory: a pixel whose log
// luminance moved (k + 0.5) thresholds from its reference fires k events and its reference moves k
// thresholds, so every response is known in advance. Each (sensor, frame) gets its own k and
// polarity, so a batch that carries another frame's or another sensor's events is told apart.
//
// HOW TO RUN (a real RHI; under -nullrhi nothing is read back and each test says NOT RUN)
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -RenderOffScreen -NoLiveCoding -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.DVS.GpuReadback;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "Misc/App.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/FileManager.h"
#include "Kismet/KismetRenderingLibrary.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "TextureResource.h"
#include "Dom/JsonObject.h"
#include "Misc/Crc.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

/** UDVSSensor's automation fence for these tests (its friend). */
struct FRSDVSGpuReadbackTestAccess
{
    static FReadbackRendezvous& Rendezvous(UDVSSensor* Dvs) { return Dvs->Pipeline.GetRendezvous(); }
    /** The generator the sensor holds: "GPU", "CPU", or "none". */
    static FString GeneratorKind(const UDVSSensor* Dvs)
    {
        if (!Dvs->Generator) { return TEXT("none"); }
        return Dvs->Generator->GetProcessingMode() == EDVSProcessingMode::GPU ? TEXT("GPU") : TEXT("CPU");
    }
    /** Requests the generator holds, not yet handed back. */
    static int32 GeneratorPending(const UDVSSensor* Dvs) { return Dvs->Generator ? Dvs->Generator->GetPendingCount() : 0; }
    /** Batches held for their frame's source RGB (ExportOrHoldBatch). */
    static TArray<int64> HeldFrames(const UDVSSensor* Dvs)
    {
        TArray<int64> Out;
        for (const FDVSEventBatch& B : Dvs->BatchesAwaitingSourceRgb) { Out.Add(B.FrameNumber); }
        return Out;
    }
    /** The per-tick batch export alone (ProcessCompletedBatches): takes landed batches, exports or holds them, and
     *  lands no source RGB. */
    static void ExportLandedBatches(UDVSSensor* Dvs) { Dvs->ProcessCompletedBatches(/*bStopAtCap*/ false); }
    /** Land the source RGB in flight (LandSourceRgb), waiting (bounded) when asked. */
    static void LandSourceRgb(UDVSSensor* Dvs, bool bWait) { Dvs->LandSourceRgb(bWait, /*bStopAtCap*/ false); }
    /** Take Frame's source RGB out of its readback queue (it never lands), as a copy that never ran would leave it. */
    static void DropSourceRgb(UDVSSensor* Dvs, int64 Frame)
    {
        int32 Ready = 0, Failed = 0, InFlight = 0;
        Dvs->SourceRgbReadback->DiscardThrough(Frame, Ready, Failed, InFlight);
    }
};

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr int32 ReadbackW = 8;
    constexpr int32 ReadbackH = 6;
    constexpr int32 ReadbackPixels = ReadbackW * ReadbackH;
    constexpr int32 NumSensors = 3;
    constexpr int32 NumFrames = 4;           // frame 0 takes the reference; frames 1..3 respond
    constexpr float Threshold = 0.2f;

    /** One (sensor, frame) response: every pixel fires K events of one polarity (K 0: none). */
    struct FResponse
    {
        int32 K = 0;
        uint8 Polarity = DVSPolarity::Positive;
        int64 Signed() const { return (Polarity == DVSPolarity::Positive ? 1 : -1) * static_cast<int64>(K) * ReadbackPixels; }
    };

    /** The grey level each sensor's target is cleared to on each frame, and what it must answer. Every
     *  (sensor, frame >= 1) has its own K (1..9, under the generators' 10-per-pixel cap); polarity alternates. */
    void PlanStimulus(float LogEpsilon, float (&OutLum)[NumSensors][NumFrames], FResponse (&OutWant)[NumSensors][NumFrames])
    {
        for (int32 S = 0; S < NumSensors; ++S)
        {
            double Reference = 0.5;                                    // log luminance of frame 0
            OutLum[S][0] = static_cast<float>(FMath::Exp(Reference) - LogEpsilon);
            OutWant[S][0] = FResponse();
            for (int32 F = 1; F < NumFrames; ++F)
            {
                const int32 K = 1 + S * (NumFrames - 1) + (F - 1);
                const bool bUp = ((S + F) % 2) == 1;
                const double Sign = bUp ? 1.0 : -1.0;
                // (K + 0.5) thresholds from the reference: K events, the half-threshold margin absorbs the
                // target's storage rounding; the reference moves K thresholds, as both generators move it.
                const double Target = Reference + Sign * (K + 0.5) * Threshold;
                Reference += Sign * K * Threshold;
                OutLum[S][F] = static_cast<float>(FMath::Exp(Target) - LogEpsilon);
                OutWant[S][F].K = K;
                OutWant[S][F].Polarity = bUp ? DVSPolarity::Positive : DVSPolarity::Negative;
            }
        }
    }

    UDVSSensor* MakeReadbackDvs(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name,
        EDVSProcessingMode Mode, EDVSReadbackMode Readback)
    {
        UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor, FName(Name));
        Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        Dvs->GetCommonSettings().bExportFrameMetadata = false;
        Dvs->Outputs.Reset();
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("events"), EDVSOutputType::EventsCSV));
        Dvs->bEnableVisualizationRT = false;
        Dvs->Config.ProcessingMode = Mode;
        Dvs->Config.ReadbackMode = Readback;
        Dvs->Config.InputMode = EDVSInputMode::Radiance;
        Dvs->Config.PositiveThreshold = Threshold;
        Dvs->Config.NegativeThreshold = Threshold;
        Dvs->Config.SigmaPositive = 0.0f;
        Dvs->Config.SigmaNegative = 0.0f;
        Dvs->Config.RefractoryPeriodNs = 0;
        Dvs->Config.TimestampMode = EDVSTimestampMode::Uniform;
        Dvs->ImageWidth = ReadbackW;
        Dvs->ImageHeight = ReadbackH;
        Fx.HostActor->AddInstanceComponent(Dvs);
        Dvs->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Dvs));
        return Dvs;
    }

    /** What one batch holds, as a response: K and polarity when every pixel fired the same count of one
     *  polarity, else a description of the mix. */
    FString DescribeBatch(const FDVSEventBatch& Batch, int64& OutSigned, bool& bOutUniform, FResponse& OutAs)
    {
        TArray<int32> PerPixel;
        PerPixel.SetNumZeroed(ReadbackPixels);
        int32 Pos = 0;
        int32 Neg = 0;
        int32 OutOfRange = 0;
        for (const FDVSEvent& E : Batch.Events)
        {
            (E.Polarity == DVSPolarity::Positive ? Pos : Neg)++;
            if (E.X < ReadbackW && E.Y < ReadbackH) { PerPixel[E.Y * ReadbackW + E.X]++; }
            else { ++OutOfRange; }
        }
        OutSigned = static_cast<int64>(Pos) - Neg;
        const int32 K0 = PerPixel[0];
        bool bSame = OutOfRange == 0 && (Pos == 0 || Neg == 0);
        for (int32 Count : PerPixel) { bSame &= Count == K0; }
        bOutUniform = bSame;
        OutAs.K = K0;
        OutAs.Polarity = Neg > 0 ? DVSPolarity::Negative : DVSPolarity::Positive;
        int32 MinK = MAX_int32;
        int32 MaxK = 0;
        for (int32 Count : PerPixel) { MinK = FMath::Min(MinK, Count); MaxK = FMath::Max(MaxK, Count); }
        return FString::Printf(TEXT("%d events (%d ON, %d OFF), per pixel %d..%d%s"),
            Batch.Events.Num(), Pos, Neg, MinK, MaxK, OutOfRange ? *FString::Printf(TEXT(", %d outside the image"), OutOfRange) : TEXT(""));
    }

    /** One frame's events as the sensor's EventsCSV output wrote them (x,y,t,p rows after a header);
     *  false when the file does not exist (a frame with no events writes none). */
    bool ReadEventFile(const FString& Path, FDVSEventBatch& OutBatch)
    {
        TArray<FString> Lines;
        if (!FPaths::FileExists(Path) || !FFileHelper::LoadFileToStringArray(Lines, *Path))
        {
            return false;
        }
        for (int32 I = 1; I < Lines.Num(); ++I)   // line 0 is the header
        {
            TArray<FString> Cells;
            if (Lines[I].ParseIntoArray(Cells, TEXT(",")) != 4) { continue; }
            FDVSEvent E;
            E.X = static_cast<uint16>(FCString::Atoi(*Cells[0]));
            E.Y = static_cast<uint16>(FCString::Atoi(*Cells[1]));
            E.Polarity = static_cast<uint8>(FCString::Atoi(*Cells[3]));
            OutBatch.Events.Add(E);
        }
        return true;
    }

    /** Whether Batch is the planned response Want; when not, an error naming whose planned response
     *  (if any) it carries instead. */
    bool CheckResponse(FAutomationTestBase& T, const FDVSEventBatch& Batch, const FResponse (&Want)[NumSensors][NumFrames],
        int32 S, int32 F, const TCHAR* Source)
    {
        int64 GotSigned = 0;
        bool bUniform = false;
        FResponse As;
        const FString Got = DescribeBatch(Batch, GotSigned, bUniform, As);
        const FResponse& W = Want[S][F];
        const bool bRight = bUniform && GotSigned == W.Signed()
            && (W.K == 0 ? Batch.Events.Num() == 0 : (As.K == W.K && As.Polarity == W.Polarity));
        if (bRight)
        {
            return true;
        }
        // Whose response did it carry? Every planned (sensor, frame) has its own signed total.
        FString Whose = TEXT("no planned response");
        for (int32 S2 = 0; S2 < NumSensors; ++S2)
        {
            for (int32 F2 = 1; F2 < NumFrames; ++F2)
            {
                if (bUniform && Want[S2][F2].Signed() == GotSigned && GotSigned != 0)
                {
                    Whose = FString::Printf(TEXT("sensor %d frame %d's response"), S2, F2);
                }
            }
        }
        if (GotSigned == 0 && Batch.Events.Num() == 0) { Whose = TEXT("no events"); }
        T.AddError(FString::Printf(TEXT("sensor %d frame %d (%s): got %s; want %d events per pixel %s (%lld signed) — it holds %s"),
            S, F, Source, *Got, W.K, W.Polarity == DVSPolarity::Positive ? TEXT("ON") : TEXT("OFF"), W.Signed(), *Whose));
        return false;
    }

    /** How the test captures: each capture synchronous (it exports its own frame before it returns,
     *  read from GetLastBatch), or asynchronous (no capture waits; every batch comes back through the
     *  generator's poll or the session end's flush, read from the event files by frame number). */
    enum class ECaptureKind : uint8 { Synchronous, Asynchronous };

    /** Three DVS sensors of one generator kind in one world, stepped in turn on every frame; each
     *  sensor's exported batch per frame is compared with its own planned response. */
    void RunEachSensorItsOwnFrame(FAutomationTestBase& T, EDVSProcessingMode Mode, EDVSReadbackMode Readback,
        ECaptureKind Capture, const TCHAR* Leaf)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        const FString Dir = FSensorInterfaceUtils::ResolveOutputPath(FString(TEXT("RealisticSensorsTests/DVSGpuReadback")) / Leaf);
        IFileManager::Get().DeleteDirectory(*Dir, false, true);
        Fx.Controller->OutputPath = Dir;
        Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;

        UDVSSensor* Sensors[NumSensors] = {};
        for (int32 S = 0; S < NumSensors; ++S)
        {
            Sensors[S] = MakeReadbackDvs(Fx, *FString::Printf(TEXT("DvsReadback%d"), S), Mode, Readback);
        }
        Fx.Controller->StartCapturing();
        const FString WantKind = Mode == EDVSProcessingMode::GPU ? TEXT("GPU") : TEXT("CPU");
        for (UDVSSensor* Dvs : Sensors)
        {
            if (!Dvs->IsInitialized() || !Dvs->GetRenderTarget())
            {
                T.AddError(FString::Printf(TEXT("%s did not initialize (or has no render target) under this RHI"), *Dvs->GetName()));
                Fx.Controller->StopCapturing();
                return;
            }
            // A fallback to the other generator would pass a GPU test without running the GPU path.
            const FString Kind = FRSDVSGpuReadbackTestAccess::GeneratorKind(Dvs);
            if (Kind != WantKind)
            {
                T.AddError(FString::Printf(TEXT("%s runs the %s generator, not the %s one this test is about"),
                    *Dvs->GetName(), *Kind, *WantKind));
                Fx.Controller->StopCapturing();
                return;
            }
        }

        float Lum[NumSensors][NumFrames];
        FResponse Want[NumSensors][NumFrames];
        PlanStimulus(Sensors[0]->Config.LogEpsilon, Lum, Want);

        int32 Wrong = 0;
        for (int32 F = 0; F < NumFrames; ++F)
        {
            for (int32 S = 0; S < NumSensors; ++S)
            {
                UDVSSensor* Dvs = Sensors[S];
                UKismetRenderingLibrary::ClearRenderTarget2D(Fx.World, Dvs->GetRenderTarget(),
                    FLinearColor(Lum[S][F], Lum[S][F], Lum[S][F], 1.0f));
                FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(F, 1.0 + 0.1 * static_cast<double>(F), INDEX_NONE);
                Timing.bSynchronous = Capture == ECaptureKind::Synchronous;
                FRSDVSGpuReadbackTestAccess::Rendezvous(Dvs).BeginTick();
                Dvs->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);   // what PerformCapture records
                Dvs->ProcessCapturedData(Timing);
                if (Capture == ECaptureKind::Asynchronous)
                {
                    continue;   // read from the files after the session's flush
                }

                // A synchronous capture exports its own frame before it returns: the last batch is frame F's.
                const FDVSEventBatch& Batch = Dvs->GetLastBatch();
                if (Batch.FrameNumber != F)
                {
                    T.AddError(FString::Printf(TEXT("sensor %d frame %d: the capture exported no batch for its frame (last batch is frame %lld)"),
                        S, F, Batch.FrameNumber));
                    ++Wrong;
                    continue;
                }
                Wrong += CheckResponse(T, Batch, Want, S, F, TEXT("its capture's batch")) ? 0 : 1;
            }
            if (Capture == ECaptureKind::Asynchronous)
            {
                // As an engine frame ends: the frame's commands reach the GPU and it has a frame's time
                // to finish, so an earlier frame can land and be exported through a later capture's own
                // (non-blocking) poll. Without the wait none landed before the session end's flush
                // (measured: 0 of 4 per sensor; with it, 2 of the 3 non-empty ones).
                FlushRenderingCommands();
                FPlatformProcess::Sleep(0.1f);
            }
        }

        if (Capture == ECaptureKind::Asynchronous)
        {
            FString Pending;
            for (UDVSSensor* Dvs : Sensors)
            {
                Pending += FString::Printf(TEXT(" %d/%d"), Dvs->GetDVSStats().TotalBatchesExported,
                    FRSDVSGpuReadbackTestAccess::GeneratorPending(Dvs));
            }
            // NOTE: reported, not asserted: how many land before the flush depends on the GPU's timing.
            T.AddInfo(FString::Printf(TEXT("per sensor, after the last capture and before the session end's flush, "
                                           "non-empty batches exported by the captures' own polls / requests still held:%s"), *Pending));
        }
        Fx.Controller->StopCapturing();   // the session end's flush exports what is still in flight
        FSensorExportUtils::FlushPendingExports(5.0f);

        if (Capture == ECaptureKind::Asynchronous)
        {
            for (int32 S = 0; S < NumSensors; ++S)
            {
                const FDVSPipelineStats Stats = Sensors[S]->GetDVSStats();
                if (Stats.FailedBatches != 0)
                {
                    T.AddError(FString::Printf(TEXT("sensor %d: the generator lost frames (%d failed)"),
                        S, Stats.FailedBatches));
                }
                const FString EventsDir = Dir / Fx.HostActor->GetName() / Sensors[S]->GetName() / TEXT("events");
                for (int32 F = 0; F < NumFrames; ++F)
                {
                    FDVSEventBatch Batch;
                    const FString Path = EventsDir / FString::Printf(TEXT("%06d.csv"), F);
                    const bool bFile = ReadEventFile(Path, Batch);
                    if (!bFile && Want[S][F].K > 0)
                    {
                        T.AddError(FString::Printf(TEXT("sensor %d frame %d: no event file at %s; want %d events per pixel"),
                            S, F, *Path, Want[S][F].K));
                        ++Wrong;
                        continue;
                    }
                    Wrong += CheckResponse(T, Batch, Want, S, F, TEXT("its event file")) ? 0 : 1;
                }
            }
        }
        T.AddInfo(FString::Printf(TEXT("%d of %d sensor-frames held their own response"),
            NumSensors * NumFrames - Wrong, NumSensors * NumFrames));

        for (UDVSSensor* Dvs : Sensors) { static_cast<ISensorInterface*>(Dvs)->ShutdownSensor(); }
    }

    /** False, with the NOT RUN warning the lanes read, when nothing can be read back (-nullrhi). */
    bool CanReadBack(FAutomationTestBase& T)
    {
        // FApp::CanEverRender is false under -nullrhi (it parses the flag), and needs no RHI module link.
        if (FApp::CanEverRender())
        {
            return true;
        }
        // NOTE: under -nullrhi no render target has a resource and no generator reads a pixel. Said out loud
        // rather than passed silently; "NOT RUN" is what tools/lanes/cpp_verdict.py (SELF_NOT_RUN_MARK) lists,
        // and the full lane's cpp-gpu step fails it on a real RHI.
        T.AddWarning(TEXT("NOT RUN: under NullRHI nothing is read back, so this test checked nothing. It runs with a "
                          "real RHI only: -RenderOffScreen (command at the top of DVSGpuReadbackTests.cpp)"));
        return false;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSGpuReadbackBlockingTest,
    "RealisticSensors.DVS.GpuReadback.EachSensorItsOwnFrame.Blocking", TestFlags)

bool FRSDVSGpuReadbackBlockingTest::RunTest(const FString& Parameters)
{
    if (CanReadBack(*this))
    {
        RunEachSensorItsOwnFrame(*this, EDVSProcessingMode::GPU, EDVSReadbackMode::Blocking, ECaptureKind::Synchronous, TEXT("Blocking"));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSGpuReadbackAsyncTest,
    "RealisticSensors.DVS.GpuReadback.EachSensorItsOwnFrame.Async", TestFlags)

bool FRSDVSGpuReadbackAsyncTest::RunTest(const FString& Parameters)
{
    if (CanReadBack(*this))
    {
        RunEachSensorItsOwnFrame(*this, EDVSProcessingMode::GPU, EDVSReadbackMode::Async, ECaptureKind::Synchronous, TEXT("Async"));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSGpuReadbackAsyncCaptureTest,
    "RealisticSensors.DVS.GpuReadback.EachSensorItsOwnFrame.AsyncCapture", TestFlags)

bool FRSDVSGpuReadbackAsyncCaptureTest::RunTest(const FString& Parameters)
{
    if (CanReadBack(*this))
    {
        RunEachSensorItsOwnFrame(*this, EDVSProcessingMode::GPU, EDVSReadbackMode::Async, ECaptureKind::Asynchronous, TEXT("AsyncCapture"));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSGpuReadbackCpuControlTest,
    "RealisticSensors.DVS.GpuReadback.EachSensorItsOwnFrame.CpuControl", TestFlags)

bool FRSDVSGpuReadbackCpuControlTest::RunTest(const FString& Parameters)
{
    if (CanReadBack(*this))
    {
        RunEachSensorItsOwnFrame(*this, EDVSProcessingMode::CPU, EDVSReadbackMode::Blocking, ECaptureKind::Synchronous, TEXT("CpuControl"));
    }
    return true;
}

// ============================================================================
// Output pin (perf fix 2): DVS output as a function of its input, on the real generators
// ============================================================================

namespace
{
    constexpr int32 PinW = 160;              // 19200 pixels: more than one RS::ForEachPixelParallel chunk (16384)
    constexpr int32 PinH = 120;
    constexpr int32 PinPixels = PinW * PinH;
    constexpr int32 PinFrames = 6;

    /** One frame's outputs, as CRC32 of the file bytes (0: no file). */
    struct FPinDigest
    {
        uint32 Events = 0;
        uint32 Rgb = 0;
        uint32 Viz = 0;
        bool operator==(const FPinDigest& O) const { return Events == O.Events && Rgb == O.Rgb && Viz == O.Viz; }
    };

    // NOTE: recorded from RS 36e2091a, before perf fix 2 (source RGB read with ReadLinearColorPixels and
    // tonemapped serially, the CPU generator reading its input inside the capture, the GPU generator waiting
    // on a render fence per batch), in all four ways, on both generators: they wrote the same bytes, so one
    // table pins both. A change that moves any of these bytes changes DVS output, not its cost.
    // Columns: the events CSV, the source RGB PNG, the visualization PNG (frame 0 takes the reference: no events).
    const FPinDigest PinDigests[PinFrames] = {
        { 0x00000000u, 0x6530f798u, 0xa814eadbu }, { 0x59752ca9u, 0x14009f0fu, 0x834f6061u },
        { 0x8480166bu, 0x9f2547fbu, 0xf89260d9u }, { 0x3a32149cu, 0x9bc37ffdu, 0xb2518280u },
        { 0xfcb1b475u, 0xd7bb0ff4u, 0xe85aa412u }, { 0x070a8463u, 0x883194a8u, 0x28a07037u },
    };

    /** Frame F's stimulus: smooth bands under a 16-px checker that MOVE 7 px right and 3 px down per frame (every
     *  frame differs from the one before), a strip darker than the auto-exposure's luminance floor (1e-4: left out
     *  of its mean), and a hot corner that brightens each frame. The three channels differ. */
    void MakePinStimulus(int32 F, TArray<FLinearColor>& Out)
    {
        Out.SetNumUninitialized(PinPixels);
        for (int32 Y = 0; Y < PinH; ++Y)
        {
            for (int32 X = 0; X < PinW; ++X)
            {
                const int32 U = X - 7 * F;
                const int32 V = Y - 3 * F;
                double L = 0.05 + 0.9 * (0.5 + 0.5 * FMath::Sin(U * 0.11) * FMath::Cos(V * 0.07));
                if ((((U >> 4) + (V >> 4)) & 1) != 0) { L *= 3.0; }
                if (X < 8) { L = 1e-5; }
                if (X >= PinW - 10 && Y < 10) { L = 40.0 + 5.0 * F; }
                Out[Y * PinW + X] = FLinearColor(static_cast<float>(L * 0.8), static_cast<float>(L), static_cast<float>(L * 1.3), 1.0f);
            }
        }
    }

    /** Write Pixels into the sensor's render target (RGBA32f: the floats as they are). */
    void WritePinTarget(UTextureRenderTarget2D* RT, const TArray<FLinearColor>& Pixels)
    {
        FTextureRenderTargetResource* Resource = RT->GameThread_GetRenderTargetResource();
        ENQUEUE_RENDER_COMMAND(RSDvsPinStimulus)([Resource, Copy = Pixels](FRHICommandListImmediate& RHICmdList)
        {
            RHICmdList.UpdateTexture2D(Resource->GetRenderTargetTexture(), 0, FUpdateTextureRegion2D(0, 0, 0, 0, PinW, PinH),
                PinW * sizeof(FLinearColor), reinterpret_cast<const uint8*>(Copy.GetData()));
        });
    }

    UDVSSensor* MakePinDvs(RealisticSensorsTests::FControllerFixture& Fx, EDVSProcessingMode Mode, EDVSReadbackMode Readback)
    {
        UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor, FName(TEXT("DvsPin")));
        Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        Dvs->GetCommonSettings().bExportFrameMetadata = true;
        Dvs->Outputs.Reset();
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("events"), EDVSOutputType::EventsCSV));
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("viz"), EDVSOutputType::Visualization));
        Dvs->Outputs.Add(FDVSOutputConfig(true, TEXT("rgb"), EDVSOutputType::SourceRGB));
        Dvs->bEnableVisualizationRT = false;
        Dvs->Config.ProcessingMode = Mode;
        Dvs->Config.ReadbackMode = Readback;
        Dvs->Config.InputMode = EDVSInputMode::Radiance;
        Dvs->Config.PositiveThreshold = 0.2f;
        Dvs->Config.NegativeThreshold = 0.25f;
        Dvs->Config.SigmaPositive = 0.05f;               // per-pixel threshold mismatch
        Dvs->Config.SigmaNegative = 0.05f;
        Dvs->Config.RefractoryPeriodNs = 30000000;       // 30 ms of a 100 ms window: prunes, and needs frame order
        Dvs->Config.TimestampMode = EDVSTimestampMode::Stochastic;
        Dvs->Config.SigmaTimestamp = 0.3f;
        Dvs->Config.TimestampSeeding = EDVSTimestampSeeding::Global;   // one stream across frames: needs frame order
        Dvs->Config.TraversalPattern = EDVSTraversalPattern::RandomShuffle;
        Dvs->ImageWidth = PinW;
        Dvs->ImageHeight = PinH;
        Fx.HostActor->AddInstanceComponent(Dvs);
        Dvs->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Dvs));
        return Dvs;
    }

    uint32 FileCrc(const FString& Path)
    {
        TArray<uint8> Bytes;
        return FFileHelper::LoadFileToArray(Bytes, *Path, FILEREAD_Silent) ? FCrc::MemCrc32(Bytes.GetData(), Bytes.Num()) : 0u;
    }

    /** Whether frame F's metadata lists its own source-RGB file in output_files. */
    bool MetadataListsRgb(const FString& SensorDir, int32 F)
    {
        FString Text;
        if (!FFileHelper::LoadFileToString(Text, *(SensorDir / TEXT("metadata") / FString::Printf(TEXT("%06d.json"), F))))
        {
            return false;
        }
        TSharedPtr<FJsonObject> Root;
        if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid())
        {
            return false;
        }
        const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
        if (!Root->TryGetArrayField(TEXT("output_files"), Files))
        {
            return false;
        }
        const FString Want = FString::Printf(TEXT("rgb/%06d.png"), F);
        for (const TSharedPtr<FJsonValue>& V : *Files)
        {
            if (V.IsValid() && V->AsString().Replace(TEXT("\\"), TEXT("/")).EndsWith(Want)) { return true; }
        }
        return false;
    }

    /** One way of running the pin: one sensor, PinFrames frames of the moving stimulus, every frame's outputs read
     *  back from disk after the session end. False (with an error) when it could not run. */
    bool RunPinOnce(FAutomationTestBase& T, EDVSProcessingMode Mode, EDVSReadbackMode Readback, ECaptureKind Capture,
        const FString& Leaf, TArray<FPinDigest>& Out, TFunction<void(UDVSSensor*, int32)> BeforeCapture = nullptr,
        bool bSettleBetweenFrames = true)
    {
        RealisticSensorsTests::FControllerFixture Fx;
        const FString Dir = FSensorInterfaceUtils::ResolveOutputPath(FString(TEXT("RealisticSensorsTests/DVSOutputPin")) / Leaf);
        IFileManager::Get().DeleteDirectory(*Dir, false, true);
        Fx.Controller->OutputPath = Dir;
        Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;

        UDVSSensor* Dvs = MakePinDvs(Fx, Mode, Readback);
        Fx.Controller->StartCapturing();
        if (!Dvs->IsInitialized() || !Dvs->GetRenderTarget())
        {
            T.AddError(FString::Printf(TEXT("%s: the sensor did not initialize (or has no render target)"), *Leaf));
            Fx.Controller->StopCapturing();
            return false;
        }
        const FString WantKind = Mode == EDVSProcessingMode::GPU ? TEXT("GPU") : TEXT("CPU");
        if (FRSDVSGpuReadbackTestAccess::GeneratorKind(Dvs) != WantKind)
        {
            T.AddError(FString::Printf(TEXT("%s: the sensor runs the %s generator, not the %s one"), *Leaf,
                *FRSDVSGpuReadbackTestAccess::GeneratorKind(Dvs), *WantKind));
            Fx.Controller->StopCapturing();
            return false;
        }

        TArray<FLinearColor> Stimulus;
        for (int32 F = 0; F < PinFrames; ++F)
        {
            MakePinStimulus(F, Stimulus);
            WritePinTarget(Dvs->GetRenderTarget(), Stimulus);
            if (BeforeCapture) { BeforeCapture(Dvs, F); }
            FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(F, 1.0 + 0.1 * static_cast<double>(F), INDEX_NONE);
            Timing.bSynchronous = Capture == ECaptureKind::Synchronous;
            FRSDVSGpuReadbackTestAccess::Rendezvous(Dvs).BeginTick();
            Dvs->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);   // what PerformCapture records
            Dvs->ProcessCapturedData(Timing);
            if (Capture == ECaptureKind::Asynchronous && bSettleBetweenFrames)
            {
                FlushRenderingCommands();     // as a frame end does (RunEachSensorItsOwnFrame's note)
                FPlatformProcess::Sleep(0.05f);
            }
        }
        Fx.Controller->StopCapturing();
        FSensorExportUtils::FlushPendingExports(5.0f);

        const FString SensorDir = Dir / Fx.HostActor->GetName() / Dvs->GetName();
        Out.SetNum(PinFrames);
        for (int32 F = 0; F < PinFrames; ++F)
        {
            Out[F].Events = FileCrc(SensorDir / TEXT("events") / FString::Printf(TEXT("%06d.csv"), F));
            Out[F].Rgb = FileCrc(SensorDir / TEXT("rgb") / FString::Printf(TEXT("%06d.png"), F));
            Out[F].Viz = FileCrc(SensorDir / TEXT("viz") / FString::Printf(TEXT("%06d.png"), F));
            if (Out[F].Rgb == 0 || Out[F].Viz == 0)
            {
                T.AddError(FString::Printf(TEXT("%s frame %d: no %s file"), *Leaf, F, Out[F].Rgb == 0 ? TEXT("source-RGB") : TEXT("visualization")));
            }
            if (F > 0 && Out[F].Events == 0)
            {
                T.AddError(FString::Printf(TEXT("%s frame %d: no event file (the moving stimulus fires events every frame)"), *Leaf, F));
            }
            if (!MetadataListsRgb(SensorDir, F))
            {
                T.AddError(FString::Printf(TEXT("%s frame %d: its metadata does not list its own source RGB"), *Leaf, F));
            }
        }
        static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
        return true;
    }

    /** The pin for one generator: four ways (Async / Blocking readback, each with synchronous and asynchronous
     *  captures), each against the pinned table; the digests are printed as the table's source line. */
    void RunOutputPin(FAutomationTestBase& T, EDVSProcessingMode Mode, const FPinDigest (&Pinned)[PinFrames])
    {
        struct FWay { EDVSReadbackMode Readback; ECaptureKind Capture; const TCHAR* Name; };
        const FWay Ways[] = {
            { EDVSReadbackMode::Async,    ECaptureKind::Asynchronous, TEXT("AsyncReadback_AsyncCapture") },
            { EDVSReadbackMode::Async,    ECaptureKind::Synchronous,  TEXT("AsyncReadback_SyncCapture") },
            { EDVSReadbackMode::Blocking, ECaptureKind::Asynchronous, TEXT("BlockingReadback_AsyncCapture") },
            { EDVSReadbackMode::Blocking, ECaptureKind::Synchronous,  TEXT("BlockingReadback_SyncCapture") },
        };
        const TCHAR* Gen = Mode == EDVSProcessingMode::GPU ? TEXT("Gpu") : TEXT("Cpu");
        for (const FWay& W : Ways)
        {
            TArray<FPinDigest> Got;
            if (!RunPinOnce(T, Mode, W.Readback, W.Capture, FString::Printf(TEXT("%s_%s"), Gen, W.Name), Got))
            {
                continue;
            }
            FString Table;
            for (int32 F = 0; F < PinFrames; ++F)
            {
                Table += FString::Printf(TEXT("{ 0x%08xu, 0x%08xu, 0x%08xu }, "), Got[F].Events, Got[F].Rgb, Got[F].Viz);
                if (!(Got[F] == Pinned[F]))
                {
                    T.AddError(FString::Printf(TEXT("%s %s frame %d: events/rgb/viz CRC %08x/%08x/%08x, pinned %08x/%08x/%08x"),
                        Gen, W.Name, F, Got[F].Events, Got[F].Rgb, Got[F].Viz, Pinned[F].Events, Pinned[F].Rgb, Pinned[F].Viz));
                }
            }
            T.AddInfo(FString::Printf(TEXT("%s %s digests: %s"), Gen, W.Name, *Table));
        }
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOutputPinGpuTest,
    "RealisticSensors.DVS.GpuReadback.OutputPin.GpuGenerator", TestFlags)

bool FRSDVSOutputPinGpuTest::RunTest(const FString& Parameters)
{
    if (CanReadBack(*this))
    {
        RunOutputPin(*this, EDVSProcessingMode::GPU, PinDigests);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSOutputPinCpuTest,
    "RealisticSensors.DVS.GpuReadback.OutputPin.CpuGenerator", TestFlags)

bool FRSDVSOutputPinCpuTest::RunTest(const FString& Parameters)
{
    if (CanReadBack(*this))
    {
        RunOutputPin(*this, EDVSProcessingMode::CPU, PinDigests);
    }
    return true;
}

// ============================================================================
// Perf fix 2 review: thresholds at capture; a source RGB held, then given up
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSConfigAtCaptureTest,
    "RealisticSensors.DVS.GpuReadback.OutputPin.ConfigAtCapture", TestFlags)

bool FRSDVSConfigAtCaptureTest::RunTest(const FString& Parameters)
{
    // The per-frame settings change before every capture (SetConfig, as configure_sensor does): thresholds, the
    // refractory period and the event cap (it binds: the pin's frames have ~27k events). Blocking readback with
    // synchronous captures computes each frame in its capture: the reference. Async readback with asynchronous
    // captures and nothing settled between them keeps frames in flight across the changes: each must still be
    // computed with ITS capture's settings, so every event file equals the reference's. Both generators.
    if (!CanReadBack(*this))
    {
        return true;
    }
    auto Thresholds = [](UDVSSensor* Dvs, int32 F)
    {
        FDVSConfig C = Dvs->Config;
        C.PositiveThreshold = 0.15f + 0.04f * F;
        C.NegativeThreshold = 0.30f - 0.03f * F;
        C.RefractoryPeriodNs = 10000000LL + 7000000LL * F;
        C.MaxEventsPerFrame = 24000 - 3000 * F;
        Dvs->SetConfig(C);
    };
    for (const EDVSProcessingMode Mode : { EDVSProcessingMode::CPU, EDVSProcessingMode::GPU })
    {
        const TCHAR* Gen = Mode == EDVSProcessingMode::GPU ? TEXT("Gpu") : TEXT("Cpu");
        TArray<FPinDigest> Ref, Got;
        if (!RunPinOnce(*this, Mode, EDVSReadbackMode::Blocking, ECaptureKind::Synchronous,
                FString::Printf(TEXT("Thresholds_%s_Ref"), Gen), Ref, Thresholds)
            || !RunPinOnce(*this, Mode, EDVSReadbackMode::Async, ECaptureKind::Asynchronous,
                FString::Printf(TEXT("Thresholds_%s_Async"), Gen), Got, Thresholds, /*bSettleBetweenFrames*/ false))
        {
            continue;
        }
        int32 Changed = 0;
        for (int32 F = 1; F < PinFrames; ++F)
        {
            Changed += Ref[F].Events != PinDigests[F].Events ? 1 : 0;
            TestEqual(FString::Printf(TEXT("%s frame %d: events with its capture's thresholds"), Gen, F), Got[F].Events, Ref[F].Events);
        }
        TestTrue(FString::Printf(TEXT("%s: the setting changes changed the events (%d of %d frames)"), Gen, Changed, PinFrames - 1), Changed > 0);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSourceRgbHeldThenGivenUpTest,
    "RealisticSensors.DVS.GpuReadback.SourceRgb.HeldThenGivenUp", TestFlags)

bool FRSDVSSourceRgbHeldThenGivenUpTest::RunTest(const FString& Parameters)
{
    // The GPU generator, Async readback, asynchronous captures of the pinned moving stimulus:
    //  - frame 1's batch is taken while its source RGB is still in flight: it is HELD (not exported) until the RGB is
    //    out, then exported with it;
    //  - frame 3's source RGB is taken out of its queue (it can never land): given up as missed when frame 4 is in;
    //  - frame 5's likewise, with nothing after it: given up at the session end's bounded wait, as timed out.
    // Every other frame's files equal the pinned ones (no batch with another frame's RGB); 3 and 5 have no rgb file,
    // their metadata says source_rgb_lost and lists no rgb; session_stats channels.source_rgb counts both.
    if (!CanReadBack(*this))
    {
        return true;
    }
    AddExpectedMessagePlain(TEXT("was not read back"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    // ...and the session's account says so at its end, as for a camera companion channel's loss.
    AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    const FString Dir = FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests/DVSOutputPin/SourceRgbHeld"));
    IFileManager::Get().DeleteDirectory(*Dir, false, true);
    Fx.Controller->OutputPath = Dir;
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    UDVSSensor* Dvs = MakePinDvs(Fx, EDVSProcessingMode::GPU, EDVSReadbackMode::Async);
    Fx.Controller->StartCapturing();
    if (!Dvs->IsInitialized() || FRSDVSGpuReadbackTestAccess::GeneratorKind(Dvs) != TEXT("GPU"))
    {
        AddError(TEXT("the GPU DVS did not initialize"));
        Fx.Controller->StopCapturing();
        return true;
    }
    const FString SensorDir = Dir / Fx.HostActor->GetName() / Dvs->GetName();
    TArray<FLinearColor> Stimulus;
    int64 HeldSeen = INDEX_NONE;
    for (int32 F = 0; F < PinFrames; ++F)
    {
        if (F == 3 || F == 5)
        {
            // Nothing older in flight: taking F's source RGB out of its queue (DiscardThrough) takes every older one too.
            FRSDVSGpuReadbackTestAccess::LandSourceRgb(Dvs, /*bWait*/ true);
        }
        MakePinStimulus(F, Stimulus);
        WritePinTarget(Dvs->GetRenderTarget(), Stimulus);
        FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(F, 1.0 + 0.1 * static_cast<double>(F), INDEX_NONE);
        FRSDVSGpuReadbackTestAccess::Rendezvous(Dvs).BeginTick();
        Dvs->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);   // what PerformCapture records
        Dvs->ProcessCapturedData(Timing);
        if (F == 3 || F == 5)
        {
            FRSDVSGpuReadbackTestAccess::DropSourceRgb(Dvs, F);
        }
        if (F == 1)
        {
            // Let the generator's batch land while no source RGB is landed: the per-tick export alone takes it.
            for (int32 I = 0; I < 100 && FRSDVSGpuReadbackTestAccess::HeldFrames(Dvs).Num() == 0; ++I)
            {
                FlushRenderingCommands();
                FPlatformProcess::Sleep(0.01f);
                FRSDVSGpuReadbackTestAccess::ExportLandedBatches(Dvs);
            }
            const TArray<int64> Held = FRSDVSGpuReadbackTestAccess::HeldFrames(Dvs);
            if (TestTrue(TEXT("a batch whose source RGB is in flight is held"), Held.Num() > 0))
            {
                HeldSeen = Held.Last();
                FSensorExportUtils::FlushPendingExports(5.0f);
                TestFalse(FString::Printf(TEXT("...frame %lld's metadata is not written while it is held"), HeldSeen),
                    FPaths::FileExists(SensorDir / TEXT("metadata") / FString::Printf(TEXT("%06lld.json"), HeldSeen)));
            }
        }
        FlushRenderingCommands();
        FPlatformProcess::Sleep(0.05f);
    }
    Fx.Controller->StopCapturing();
    FSensorExportUtils::FlushPendingExports(5.0f);

    for (int32 F = 0; F < PinFrames; ++F)
    {
        const bool bLost = F == 3 || F == 5;
        const uint32 Events = FileCrc(SensorDir / TEXT("events") / FString::Printf(TEXT("%06d.csv"), F));
        const uint32 Rgb = FileCrc(SensorDir / TEXT("rgb") / FString::Printf(TEXT("%06d.png"), F));
        const uint32 Viz = FileCrc(SensorDir / TEXT("viz") / FString::Printf(TEXT("%06d.png"), F));
        TestEqual(FString::Printf(TEXT("frame %d: its events are the pinned ones"), F), Events, PinDigests[F].Events);
        TestEqual(FString::Printf(TEXT("frame %d: its visualization is the pinned one"), F), Viz, PinDigests[F].Viz);
        TestEqual(FString::Printf(TEXT("frame %d: its source RGB is %s"), F, bLost ? TEXT("absent") : TEXT("the pinned one")),
            Rgb, bLost ? 0u : PinDigests[F].Rgb);
        TestEqual(FString::Printf(TEXT("frame %d: its metadata %s its own source RGB"), F, bLost ? TEXT("lists no") : TEXT("lists")),
            MetadataListsRgb(SensorDir, F), !bLost);
        FString Text;
        TSharedPtr<FJsonObject> Root;
        bool bMarked = false;
        if (FFileHelper::LoadFileToString(Text, *(SensorDir / TEXT("metadata") / FString::Printf(TEXT("%06d.json"), F)))
            && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) && Root.IsValid())
        {
            const TSharedPtr<FJsonObject>* Stats = nullptr;
            bool bValue = false;
            bMarked = Root->TryGetObjectField(TEXT("dvs_stats"), Stats) && (*Stats)->TryGetBoolField(TEXT("source_rgb_lost"), bValue) && bValue;
        }
        TestEqual(FString::Printf(TEXT("frame %d: dvs_stats.source_rgb_lost"), F), bMarked, bLost);
    }

    FString ConfigText;
    TSharedPtr<FJsonObject> Config;
    const TSharedPtr<FJsonObject>* SessionStats = nullptr;
    const TSharedPtr<FJsonObject>* Channels = nullptr;
    const TSharedPtr<FJsonObject>* Channel = nullptr;
    if (TestTrue(TEXT("session_stats.channels.source_rgb is written"),
            FFileHelper::LoadFileToString(ConfigText, *(SensorDir / TEXT("sensor_config.json")))
            && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(ConfigText), Config) && Config.IsValid()
            && Config->TryGetObjectField(TEXT("session_stats"), SessionStats)
            && (*SessionStats)->TryGetObjectField(TEXT("channels"), Channels)
            && (*Channels)->TryGetObjectField(TEXT("source_rgb"), Channel)))
    {
        TestEqual(TEXT("exported_without"), static_cast<int32>((*Channel)->GetNumberField(TEXT("exported_without"))), 2);
        TestEqual(TEXT("missed (frame 3)"), static_cast<int32>((*Channel)->GetNumberField(TEXT("missed"))), 1);
        TestEqual(TEXT("timed_out (frame 5)"), static_cast<int32>((*Channel)->GetNumberField(TEXT("timed_out"))), 1);
        TestEqual(TEXT("copy_failed"), static_cast<int32>((*Channel)->GetNumberField(TEXT("copy_failed"))), 0);
        TestEqual(TEXT("no frame lost by the generator"),
            static_cast<int32>((*SessionStats)->GetNumberField(TEXT("generator_frames_dropped_incomplete"))), 0);
    }
    AddInfo(FString::Printf(TEXT("held at frame 1's export: frame %lld"), HeldSeen));
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSDVSSourceRgbLagTest,
    "RealisticSensors.DVS.GpuReadback.SourceRgb.LagDoesNotLoseIt", TestFlags)

bool FRSDVSSourceRgbLagTest::RunTest(const FString& Parameters)
{
    // A source RGB that lags its capture is still read back however far behind (the render thread held for 3 s while
    // 8 frames are captured: a GPU-bound or headless run): nothing is given up, every frame has its own source RGB.
    // The frame numbers step by 3, so a source RGB is 6 frame numbers old with only 3 in flight: an age limit (before
    // the review fix one gave up a source RGB 6 frames old) fails this before the 7-in-flight wait could rescue it.
    // CPU generator, Async readback.
    if (!CanReadBack(*this))
    {
        return true;
    }
    constexpr int32 LagFrames = 8;
    RealisticSensorsTests::FControllerFixture Fx;
    const FString Dir = FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests/DVSOutputPin/SourceRgbLag"));
    IFileManager::Get().DeleteDirectory(*Dir, false, true);
    Fx.Controller->OutputPath = Dir;
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    UDVSSensor* Dvs = MakePinDvs(Fx, EDVSProcessingMode::CPU, EDVSReadbackMode::Async);
    Fx.Controller->StartCapturing();
    if (!Dvs->IsInitialized())
    {
        AddError(TEXT("the DVS did not initialize"));
        Fx.Controller->StopCapturing();
        return true;
    }
    FlushRenderingCommands();
    ENQUEUE_RENDER_COMMAND(RSDvsHoldRenderThread)([](FRHICommandListImmediate&) { FPlatformProcess::Sleep(3.0f); });
    TArray<FLinearColor> Stimulus;
    for (int32 F = 0; F < LagFrames; ++F)
    {
        MakePinStimulus(F, Stimulus);
        WritePinTarget(Dvs->GetRenderTarget(), Stimulus);
        FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(3 * F, 1.0 + 0.1 * static_cast<double>(F), INDEX_NONE);
        FRSDVSGpuReadbackTestAccess::Rendezvous(Dvs).BeginTick();
        Dvs->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);   // what PerformCapture records
        Dvs->ProcessCapturedData(Timing);
    }
    Fx.Controller->StopCapturing();
    FSensorExportUtils::FlushPendingExports(5.0f);

    const FString SensorDir = Dir / Fx.HostActor->GetName() / Dvs->GetName();
    for (int32 F = 0; F < LagFrames; ++F)
    {
        const int32 N = 3 * F;   // the frame number
        const uint32 Rgb = FileCrc(SensorDir / TEXT("rgb") / FString::Printf(TEXT("%06d.png"), N));
        if (F < PinFrames)
        {
            TestEqual(FString::Printf(TEXT("frame %d: its source RGB is the pinned one"), F), Rgb, PinDigests[F].Rgb);
            TestEqual(FString::Printf(TEXT("frame %d: its events are the pinned ones"), F),
                FileCrc(SensorDir / TEXT("events") / FString::Printf(TEXT("%06d.csv"), N)), PinDigests[F].Events);
        }
        else
        {
            TestTrue(FString::Printf(TEXT("frame %d: it has a source RGB"), F), Rgb != 0u);
        }
        TestTrue(FString::Printf(TEXT("frame %d: its metadata lists its own source RGB"), F), MetadataListsRgb(SensorDir, N));
    }
    TestFalse(TEXT("the session lost nothing"), FRSDVSGpuReadbackTestAccess::Rendezvous(Dvs).LostAnything());
    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
