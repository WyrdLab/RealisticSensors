// Minimal UCameraSensorBase subclass for the capture-ORDER test.
// Its one readback "queue" is a fake the test fills with landed frames, so the base's
// room-making export runs without an RHI; it records the state each pass renders with.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/CameraSensorBase.h"
#include "Core/SensorOutput.h"
#include "Materials/MaterialInterface.h"
#include "Math/Float16Color.h"
#include "TestCameraSensor.generated.h"

namespace RealisticSensorsTests
{
    /** Deliver Output as frame Frame of Sensor is delivered from its frame worker, with the sensor's settings as they
     *  are now recorded as that frame's capture-time copies (RecordFrame, then
     *  DeliverCapturedFrameForTest): for a test that runs a sensor's frame computing itself.
     *  @return Whether the frame was delivered. */
    inline bool DeliverAsCapturedFrame(UCameraSensorBase& Sensor, int64 Frame, FSensorFrameOutput&& Output)
    {
        Sensor.GetFramePipelineForTest().RecordFrame(Frame);
        return Sensor.GetFramePipelineForTest().DeliverCapturedFrameForTest(Frame, MoveTemp(Output));
    }

    /** Gather Frame as the rendezvous's export gathers it, with the sensor's settings as they are now recorded as its
     *  capture-time copies (RecordFrame, then GatherAndSubmitFrame), and deliver it at once, as the
     *  next capture would (FlushFrameWorker). For an initialized sensor on the frame worker whose poll is the
     *  test's: under -nullrhi no readback lands.
     *  @return Whether the frame was gathered (true too when nothing had landed for it). */
    inline bool ExportThroughFrameWorker(UCameraSensorBase& Sensor, const FReadbackFrame& Frame)
    {
        Sensor.GetFramePipelineForTest().RecordFrame(Frame.Frame);
        const bool bGathered = Sensor.GetFramePipelineForTest().GatherAndSubmitFrame(Frame);
        Sensor.GetFramePipelineForTest().FlushFrameWorker();
        return bGathered;
    }

    /** Pixels as an Ldr8 readback frame of Width x Height lands (FSensorAsyncReadback::PollRawForFrame's bytes). */
    inline FSensorReadbackFrame MakeLdrReadbackFrame(const TArray<FColor>& Pixels, int32 Width, int32 Height)
    {
        FSensorReadbackFrame Frame;
        Frame.Format = ESensorReadbackFormat::Ldr8;
        Frame.Width = Width;
        Frame.Height = Height;
        Frame.Bytes.Append(reinterpret_cast<const uint8*>(Pixels.GetData()), Pixels.Num() * sizeof(FColor));
        return Frame;
    }

    /** Pixels as an Hdr16f readback frame lands: each one narrowed to FFloat16Color, as an RGBA16f render target
     *  holds it. What a convert gives back is the narrowed value (AsLandedHdr16), not Pixels. */
    inline FSensorReadbackFrame MakeHdr16ReadbackFrame(const TArray<FLinearColor>& Pixels, int32 Width, int32 Height)
    {
        FSensorReadbackFrame Frame;
        Frame.Format = ESensorReadbackFormat::Hdr16f;
        Frame.Width = Width;
        Frame.Height = Height;
        Frame.Bytes.SetNumUninitialized(Pixels.Num() * sizeof(FFloat16Color));
        FFloat16Color* Dst = reinterpret_cast<FFloat16Color*>(Frame.Bytes.GetData());
        for (int32 i = 0; i < Pixels.Num(); ++i) { Dst[i] = FFloat16Color(Pixels[i]); }
        return Frame;
    }

    /** What an Hdr16f readback of Pixel widens back to (FFloat16Color, then FLinearColor). */
    inline FLinearColor AsLandedHdr16(const FLinearColor& Pixel)
    {
        return FLinearColor(FFloat16Color(Pixel));
    }

    /** Pixels as an Hdr32f readback frame lands: the floats as they are (exact). */
    inline FSensorReadbackFrame MakeHdr32ReadbackFrame(const TArray<FLinearColor>& Pixels, int32 Width, int32 Height)
    {
        FSensorReadbackFrame Frame;
        Frame.Format = ESensorReadbackFormat::Hdr32f;
        Frame.Width = Width;
        Frame.Height = Height;
        Frame.Bytes.Append(reinterpret_cast<const uint8*>(Pixels.GetData()), Pixels.Num() * sizeof(FLinearColor));
        return Frame;
    }
}

/** A queue whose entries are whatever the test says, all landed unless told otherwise. */
struct FTestFakeReadbackQueue final : public IReadbackRendezvousQueue
{
    TArray<FReadbackEntrySnapshot> Entries;

    void Add(int64 Frame, bool bLanded)
    {
        FReadbackEntrySnapshot E;
        E.Frame = Frame;
        E.bComplete = bLanded;
        Entries.Add(E);
    }
    virtual void Snapshot(TArray<FReadbackEntrySnapshot>& Out) override { Out = Entries; }
    virtual void DiscardThrough(int64 Frame, int32& OutReady, int32& OutFailed, int32& OutInFlight) override
    {
        OutReady = OutFailed = OutInFlight = 0;
        Entries.RemoveAll([&](const FReadbackEntrySnapshot& E)
        {
            if (E.Frame > Frame) { return false; }
            (!E.bComplete ? OutInFlight : E.bFailed ? OutFailed : OutReady)++;
            return true;
        });
    }
};

UCLASS()
class UTestCameraSensor : public UCameraSensorBase
{
    GENERATED_BODY()

public:
    FTestFakeReadbackQueue FakeQueue;
    /** A companion channel ("channel"), in the set only when bWithCompanion. */
    FTestFakeReadbackQueue FakeCompanion;
    bool bWithCompanion = false;

    const FReadbackRendezvous& GetRendezvous() const { return Pipeline.GetRendezvous(); }

    /** The sensor's OWN frame counter (the one SetFrameCounter sets). */
    int64 GetOwnFrameCounter() const { return CurrentFrameNumber; }

    /** An "environment" a sensor keeps live: set by PrepareCapture for the frame being captured, overwritten by an
     *  export's gather with the exported frame's (as the thermal sensor's was, until its frames moved to the frame worker). */
    int64 Environment = INDEX_NONE;
    /** Environment the passes rendered with, per captured frame. */
    TMap<int64, int64> RenderedWithEnvironment;
    /** Frames gathered for the frame worker, in order: at the tick the rendezvous decided them. */
    TArray<int64> Gathered;
    /** Frames exported (delivered), in order. */
    TArray<int64> Exported;
    /** The landscape-grass record of the last frame captured (RS ADR-0036). */
    FRSLandscapeGrassFrame LastGrass;
    /** Stand-in for FlushManagedReadbacks, which blocks a REAL queue until its readback lands
     *  and cannot reach a fake one: a synchronous capture's entries are enqueued landed. */
    bool bSynchronousFlushLands = false;
    /** TimingInfo.bSynchronous of each capture, in order. */
    TArray<bool> CapturedSynchronous;
    /** Each exported frame also EMITS one queued text record ("data/NNNNNN.txt") to the sensor's
     *  sinks: a file the export queue can refuse or make wait (RealisticSensors.Export.Queue.*). */
    bool bEmitOnExport = false;
    /** Each exported frame also EMITS one image channel ("rgb") as its computing's
     *  record, with the timing its capture was given — what a real readback queue hands
     *  back with the pixels (FSensorAsyncReadback::PollRawForFrame). */
    bool bEmitImageOnExport = false;
    /** The timing each frame was captured with, by frame: the fake queue's half of "the timing
     *  travels with the pixel data". */
    TMap<int64, FSensorTimingInfo> CapturedTimings;
    /** Stands in for the thermal sensor's in-flight capture snapshots (CapturedFrames): a frame
     *  exports only while CapturedTimings still holds it, and the sensor's own teardown empties
     *  CapturedTimings before the base's runs, as thermal's does. */
    bool bExportNeedsCapturedTiming = false;
    /** OnRecordingSessionEnded calls. */
    int32 SessionEndedCount = 0;
    /** Run inside OnRecordingSessionEnded, after the base closed the session (what a sensor may do
     *  while it closes). */
    TFunction<void()> OnSessionEnded;

    virtual ESensorType GetSensorType() const override { return ESensorType::Custom; }

    virtual void OnRecordingSessionEnded() override
    {
        Super::OnRecordingSessionEnded();
        ++SessionEndedCount;
        if (OnSessionEnded)
        {
            OnSessionEnded();
        }
    }

protected:
    virtual void TeardownSensor() override
    {
        if (bExportNeedsCapturedTiming)
        {
            CapturedTimings.Empty();
        }
        Super::TeardownSensor();
    }

    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override
    {
        Out.Add(FReadbackQueueSlot{const_cast<FTestFakeReadbackQueue*>(&FakeQueue), TEXT("image"), true});
        if (bWithCompanion)
        {
            Out.Add(FReadbackQueueSlot{const_cast<FTestFakeReadbackQueue*>(&FakeCompanion), TEXT("channel"), false});
        }
    }
    virtual bool EnqueuesBaseReadback() const override { return false; }
    virtual void PrepareCapture(const FSensorTimingInfo& TimingInfo) override
    {
        Environment = TimingInfo.FrameNumber;
        LastGrass = TimingInfo.LandscapeGrass;
    }
    virtual void CapturePasses(const FSensorTimingInfo& TimingInfo) override
    {
        RenderedWithEnvironment.Add(TimingInfo.FrameNumber, Environment);
        CapturedTimings.Add(TimingInfo.FrameNumber, TimingInfo);
        CapturedSynchronous.Add(TimingInfo.bSynchronous);
        const bool bLanded = bSynchronousFlushLands && TimingInfo.bSynchronous;
        FakeQueue.Add(TimingInfo.FrameNumber, bLanded);
        if (bWithCompanion) { FakeCompanion.Add(TimingInfo.FrameNumber, bLanded); }
    }
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override
    {
        if (bExportNeedsCapturedTiming && !CapturedTimings.Contains(Frame.Frame))
        {
            return true;   // its capture state is gone: nothing to export it from, and counted exported
        }
        Environment = Frame.Frame;
        Gathered.Add(Frame.Frame);
        const FSensorTimingInfo* Own = CapturedTimings.Find(Frame.Frame);
        FSensorTimingInfo Timing = Own ? *Own : Frame.TimingInfo;   // a frame no capture made: the test landed it
        Timing.FrameNumber = Frame.Frame;
        // The pixel count the frame was captured at, as a readback returns it.
        const FIntPoint Raster = GetFrameRaster(Timing);
        OutCompute = [Timing, Raster, bText = bEmitOnExport, bImage = bEmitImageOnExport && Own]()
        {
            FSensorFrameOutput Out;
            Out.Timing = Timing;
            if (bText)
            {
                FSensorFrameRecord& Text = Out.Records.Emplace_GetRef(
                    FSensorPayload::MakeText(FString::Printf(TEXT("frame %lld"), Timing.FrameNumber)));
                Text.Channel = TEXT("data");
                Text.Extension = TEXT("txt");
                Text.DataEncoding = ESensorDataEncoding::LidarPointsCsv;   // any encoding whose payload is text
            }
            if (bImage)
            {
                TArray<FColor> Pixels;
                Pixels.Init(FColor::Black, Raster.X * Raster.Y);
                FSensorFrameRecord& Image = Out.Records.Emplace_GetRef(FSensorPayload::MakeLdr(MoveTemp(Pixels)));
                Image.Channel = TEXT("rgb");
                Image.Extension = TEXT("png");
                Image.Encoding = ESensorPixelEncoding::Bgra8Color;
                Image.Raster = Raster;
                Image.Camera = Timing.CameraIntrinsics;
            }
            return Out;
        };
        return true;
    }
    virtual void OnFrameDelivered(const FSensorFrameOutput& Output) override { Exported.Add(Output.Timing.FrameNumber); }
};

#if WITH_EDITOR
namespace RealisticSensorsTests
{
    /** The shader step's engine calls as fakes (RS ADR-0053): each ask "finds work" as AskFindsWork says, by ask
     *  number (the first ask is 0; past the end an ask finds nothing), adding jobs; its walk reports
     *  AskFindsBuilding[number] maps being built, named "M_Fake_<ask>_<i>", and AskFindsNotBuilding[number] maps nothing
     *  builds, named "M_Broken_<ask>_<i>" (none past the end); a wait empties the manager; an ask for one material is
     *  "for:<its name>". Calls holds the calls in order ("ask wait ask"). */
    struct FFakeShaderEngine
    {
        TArray<bool> AskFindsWork;
        TArray<int32> AskFindsBuilding;
        TArray<int32> AskFindsNotBuilding;
        /** The manager's state as Read reports it: a test may start it with work outstanding. */
        int32 Jobs = 0;
        bool bHasJobs = false;
        int32 Asks = 0;
        int32 Waits = 0;
        FString Calls;

        /** @return The three calls, bound to this fake (which must outlive them). */
        RS::FirstFrameShaders::FEngineCalls Make()
        {
            RS::FirstFrameShaders::FEngineCalls Out;
            Out.Ask = [this]()
            {
                const int32 Index = Asks++;
                Calls += Calls.IsEmpty() ? TEXT("ask") : TEXT(" ask");
                if (AskFindsWork.IsValidIndex(Index) && AskFindsWork[Index])
                {
                    Jobs += 5;
                    bHasJobs = true;
                }
                RS::FirstFrameShaders::FAskResult Result;
                Result.MapsBuilding = AskFindsBuilding.IsValidIndex(Index) ? AskFindsBuilding[Index] : 0;
                for (int32 i = 0; i < FMath::Min(Result.MapsBuilding, RS::FirstFrameShaders::MaxNamed); ++i)
                {
                    Result.NamedBuilding.Add(FString::Printf(TEXT("M_Fake_%d_%d"), Index, i));
                }
                Result.MapsNotBuilding = AskFindsNotBuilding.IsValidIndex(Index) ? AskFindsNotBuilding[Index] : 0;
                for (int32 i = 0; i < FMath::Min(Result.MapsNotBuilding, RS::FirstFrameShaders::MaxNamed); ++i)
                {
                    Result.NamedNotBuilding.Add(FString::Printf(TEXT("M_Broken_%d_%d"), Index, i));
                }
                return Result;
            };
            Out.AskFor = [this](UMaterialInterface* Material)
            {
                const FString Call = FString::Printf(TEXT("for:%s"), *GetNameSafe(Material));
                Calls += Calls.IsEmpty() ? Call : TEXT(" ") + Call;
            };
            Out.Wait = [this]()
            {
                ++Waits;
                Calls += Calls.IsEmpty() ? TEXT("wait") : TEXT(" wait");
                Jobs = 0;
                bHasJobs = false;
            };
            Out.Read = [this]()
            {
                RS::FirstFrameShaders::FShaderWork Work;
                Work.RemainingJobs = Jobs;
                Work.bHasJobs = bHasJobs;
                return Work;
            };
            return Out;
        }
    };
}
#endif

/** UTestCameraSensor whose shader step (RS ADR-0053) makes fake engine calls (ShaderEngine) and which cuts the camera
 *  on every render or not, as bCuts says. */
UCLASS()
class UTestShaderStepCameraSensor : public UTestCameraSensor
{
    GENERATED_BODY()

public:
    bool bCuts = true;
#if WITH_EDITOR
    RealisticSensorsTests::FFakeShaderEngine ShaderEngine;
#endif

    virtual bool CutsCameraOnEveryRender() const override { return bCuts; }

protected:
#if WITH_EDITOR
    virtual RS::FirstFrameShaders::FEngineCalls GetFirstFrameShaderCalls() const override
    {
        return const_cast<UTestShaderStepCameraSensor*>(this)->ShaderEngine.Make();
    }
#endif
};

/** UCameraSensorBase with NOTHING of the readback overridden but the class opt-out: what a
 *  sensor class gets from the base. bReadsOwnPasses stands for a class that returns false from
 *  EnqueuesBaseReadback (DVS; thermal in material mode). */
UCLASS()
class UTestPlainCameraSensor : public UCameraSensorBase
{
    GENERATED_BODY()

public:
    bool bReadsOwnPasses = false;

    const FReadbackRendezvous& GetRendezvous() const { return Pipeline.GetRendezvous(); }

    /** Releases the render target's resource, so GameThread_GetRenderTargetResource() is null from here on, as it always
     *  is under NullRHI: on a GPU too every readback enqueue is then refused (FSensorAsyncReadback::EnqueueReadback) and
     *  the scene capture skips the target. Call it after InitializeSensor: only CreateRenderTarget, from
     *  InitializeSensor, makes the resource again; nothing in PerformCapture does. For
     *  RealisticSensors.CameraSensor.RefusedReadbackIsANamedDrop, which judges a refused enqueue on any RHI. */
    void DropRenderTargetResource()
    {
        if (RenderTarget) { RenderTarget->ReleaseResource(); }
    }

    TArray<FReadbackQueueSlot> ReadbackSlots() const
    {
        TArray<FReadbackQueueSlot> Out;
        GatherReadbackSlots(Out);
        return Out;
    }

    virtual ESensorType GetSensorType() const override { return ESensorType::Custom; }

protected:
    virtual bool EnqueuesBaseReadback() const override { return !bReadsOwnPasses; }
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override { return true; }
};
