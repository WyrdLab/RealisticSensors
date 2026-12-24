// Depth, optical-flow, thermal, segmentation, cube and RGB sensors whose readback POLL is whatever the test says.
// A readback's frame is exported ticks after it was captured, with the timing that travelled with
// its pixels — not the timing of the tick that exports it. Under -nullrhi no readback ever lands,
// so the poll is the seam: these hand back a frame the test made up, stamped as another frame
// than the one "current" when the export runs (RealisticSensors.Sink.LandedFrameCarriesItsOwnStamp,
// .RecordsFromCubeFrame), or a frame whose decode state changed while it was in flight
// (RealisticSensors.Segmentation.FrameTables.*). The RGB one, the thermal one and a second one each for segmentation, depth and optical
// flow, and of the cube, also fake their readback QUEUE, so the base's rendezvous decides when a frame exports
// (RealisticSensors.CameraSensor.CaptureTimeSettings.*, RealisticSensors.Segmentation.CaptureTimeSettings.*,
// RealisticSensors.Depth.OnWorker.*, RealisticSensors.OpticalFlow.OnWorker.*, RealisticSensors.Thermal.OnWorker.*, RealisticSensors.CubeSensor.OnWorker.*), and can lose a capture's settings copies,
// so its export refuses the frame (.RefusedFrameIsLost.*, .OnWorker.NoCopyIsLost).
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/DepthSensor.h"
#include "CameraSensors/OpticalFlowSensor.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "CameraSensors/Segmentation/Thermal/ThermalFrameCompute.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "CameraSensors/SceneCaptureSensor.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "TestCameraSensor.h"
#include "TestFrameWorkerOwner.h"
#include "TestPolledSensors.generated.h"

/** What a polled readback hands back: the pixels and the timing its capture stamped. */
struct FTestPolledHdrFrame
{
    int64 Frame = INDEX_NONE;
    TArray<FLinearColor> Pixels;
    FSensorTimingInfo Timing;

    /** The landed bytes' format for PollRaw: RGBA16f, as a segmentation target holds them (Pixels narrowed), or
     *  RGBA32f (Pixels exact: a test that pins arithmetic on values a half cannot hold). */
    ESensorReadbackFormat RawFormat = ESensorReadbackFormat::Hdr16f;

    /** The frame as the raw poll hands it over: Pixels as Width x Height bytes of RawFormat; false for any other
     *  frame. */
    bool PollRaw(int64 InFrame, int32 Width, int32 Height, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) const
    {
        if (InFrame != Frame) { return false; }
        OutFrame = RawFormat == ESensorReadbackFormat::Hdr32f
            ? RealisticSensorsTests::MakeHdr32ReadbackFrame(Pixels, Width, Height)
            : RealisticSensorsTests::MakeHdr16ReadbackFrame(Pixels, Width, Height);
        OutTimingInfo = Timing;
        return true;
    }
};

UCLASS()
class UTestPolledDepthSensor : public UDepthSensor
{
    GENERATED_BODY()

public:
    FTestPolledHdrFrame Landed;
    virtual bool IsAsyncReadbackEnabled() const override { return true; }

protected:
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        return Landed.PollRaw(Frame, ImageWidth, ImageHeight, OutFrame, OutTimingInfo);
    }
};

UCLASS()
class UTestPolledFlowSensor : public UOpticalFlowSensor
{
    GENERATED_BODY()

public:
    FTestPolledHdrFrame Landed;
    virtual bool IsAsyncReadbackEnabled() const override { return true; }

protected:
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        return Landed.PollRaw(Frame, ImageWidth, ImageHeight, OutFrame, OutTimingInfo);
    }
};

/** The class pass's and the second draw's polls only: the readback queues stay the real ones (a capture still
 *  enqueues into them). Each poll hands back what the test landed (Landed, LandedInstance) at the sensor's raster. */
UCLASS()
class UTestPolledSegSensor : public USemanticSegmentationSensor
{
    GENERATED_BODY()

public:
    FTestPolledHdrFrame Landed;
    FTestPolledHdrFrame LandedInstance;

protected:
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        return Landed.PollRaw(Frame, ImageWidth, ImageHeight, OutFrame, OutTimingInfo);
    }
    virtual bool PollInstancePassForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        return LandedInstance.PollRaw(Frame, ImageWidth, ImageHeight, OutFrame, OutTimingInfo);
    }
};

UCLASS()
class UTestPolledCubeSensor : public USceneCaptureCubeSensor
{
    GENERATED_BODY()

public:
    /** The frame all six faces have landed, and each face's own timing (the export takes face 0's). */
    int64 LandedFrame = INDEX_NONE;
    FSensorTimingInfo FaceTiming[6];
    int32 FaceSide = 0;

protected:
    virtual FSensorAsyncReadback::EFramePollVerdict PollFaceForFrame(int32 Face, int64 Frame, FSensorReadbackFrame& OutFrame,
        FSensorTimingInfo& OutTimingInfo) override
    {
        if (Frame != LandedFrame) { return FSensorAsyncReadback::EFramePollVerdict::Pending; }
        TArray<FColor> Pixels;
        Pixels.Init(FColor(10 * (Face + 1), 20, 30, 0), FaceSide * FaceSide);
        OutFrame = RealisticSensorsTests::MakeLdrReadbackFrame(Pixels, FaceSide, FaceSide);
        OutTimingInfo = FaceTiming[Face];
        return FSensorAsyncReadback::EFramePollVerdict::Matched;
    }
};

/** An RGB sensor whose one readback queue ("image", required) is a fake the test lands frames in
 *  (UTestCameraSensor's), driven by the REAL capture and export: PerformCapture records the frame in
 *  flight, and a later PerformCapture's rendezvous exports it once the test lands it: it is gathered
 *  then, computed on the sensor's frame worker, and delivered by a later capture (or a flush). Its raw
 *  poll hands back a flat RGBA16f image (HdrPixel) at the raster the frame was captured at, with that capture's
 *  timing. Make it HDR (CaptureSource SCS_SceneColorHDR before InitializeSensor): its frames are HDR ones. It can hold one frame's computing at a gate, and records what its deliveries upload to the live
 *  view (RealisticSensors.CameraSensor.RgbOnWorker.*). */
UCLASS()
class UTestPolledRgbSensor : public USceneCaptureSensor
{
    GENERATED_BODY()

public:
    FTestFakeReadbackQueue FakeQueue;
    /** The timing each frame was captured with, by frame. */
    TMap<int64, FSensorTimingInfo> CapturedTimings;
    /** Frames whose capture leaves NO settings copy (neither the pipeline's nor the RGB Outputs): the pipeline
     *  refuses them. */
    TSet<int64> LoseAllCopiesOf;
    /** Frames whose capture records the pipeline's copy but not the RGB Outputs: the RGB sensor's export refuses them. */
    TSet<int64> LoseOutputsCopyOf;
    /** Every pixel of a polled frame, before it is narrowed to the RGBA16f bytes the raw poll hands back (what a
     *  convert gives back: RealisticSensorsTests::AsLandedHdr16(HdrPixel)). */
    FLinearColor HdrPixel = FLinearColor(0.25f, 0.5f, 0.75f, 1.0f);
    /** Frames the rendezvous decides whose poll finds nothing (the gather's "nothing landed" branch). */
    TSet<int64> NotLanded;
    /** A synchronous capture's frame is enqueued landed: FlushManagedReadbacks cannot reach a fake queue. */
    bool bSynchronousFlushLands = false;
    /** The frames gathered for the frame worker, in order. */
    TArray<int64> Gathered;
    /** The frame whose computing is held: it opens HoldStarted, then waits for HoldRelease without a bound (the
     *  test opens it). INDEX_NONE: none. */
    int64 HoldFrame = INDEX_NONE;
    FRSFrameWorkerGateRef HoldStarted = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    FRSFrameWorkerGateRef HoldRelease = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    /** Opened by the held computing once it has returned its output. */
    FRSFrameWorkerGateRef HoldFinished = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    /** The live-view payloads its deliveries uploaded, in order (UploadVisualizationPayload). */
    TArray<FSensorPayloadRef> Uploaded;

    virtual bool IsAsyncReadbackEnabled() const override { return true; }

    const FReadbackRendezvous& GetRendezvous() const { return Pipeline.GetRendezvous(); }

    /** Frame lands: the next capture's rendezvous exports it. */
    void Land(int64 Frame)
    {
        for (FReadbackEntrySnapshot& Entry : FakeQueue.Entries)
        {
            if (Entry.Frame == Frame) { Entry.bComplete = true; }
        }
    }

    /** The rendezvous's export of what has landed, as a capture runs it, WITHOUT the delivery of finished frames a
     *  capture makes first (FSensorFramePipeline::CollectFinishedFrames): the account's tick and ProcessCapturedData. */
    void DecideWithoutCollect(const FSensorTimingInfo& TimingInfo)
    {
        Pipeline.GetRendezvous().BeginTick();
        ProcessCapturedData(TimingInfo);
    }

    /** @return Whether the base store still holds Frame's capture-time copy. */
    bool HoldsFrameSettings(int64 Frame) const { return Pipeline.HoldsFrameSettingsForTest(Frame); }

protected:
    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override
    {
        Out.Add(FReadbackQueueSlot{const_cast<FTestFakeReadbackQueue*>(&FakeQueue), TEXT("image"), true});
    }
    virtual bool EnqueuesBaseReadback() const override { return false; }
    virtual void CapturePasses(const FSensorTimingInfo& TimingInfo) override
    {
        CapturedTimings.Add(TimingInfo.FrameNumber, TimingInfo);
        FakeQueue.Add(TimingInfo.FrameNumber, /*bLanded*/ bSynchronousFlushLands && TimingInfo.bSynchronous);
    }
    virtual void RecordFrameSettings(int64 Frame) override
    {
        if (LoseAllCopiesOf.Contains(Frame)) { Pipeline.ReleaseFrame(Frame); return; }   // the pipeline's was made just before
        if (LoseOutputsCopyOf.Contains(Frame)) { return; }
        Super::RecordFrameSettings(Frame);
    }
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override
    {
        Gathered.Add(Frame.Frame);
        const bool bGathered = Super::GatherFrame(Frame, OutCompute);
        if (OutCompute && Frame.Frame == HoldFrame)
        {
            // Gates only: the computing still touches nothing of the sensor (the frame worker's rule).
            OutCompute = [Inner = MoveTemp(OutCompute), Started = HoldStarted, Release = HoldRelease,
                Finished = HoldFinished]() mutable
            {
                Started->Open();
                Release->WaitUnbounded();
                FSensorFrameOutput Output = Inner();
                Finished->Open();
                return Output;
            };
        }
        return bGathered;
    }
    virtual void UploadVisualizationPayload(const FSensorPayloadRef& Pixels) override
    {
        Uploaded.Add(Pixels);
        Super::UploadVisualizationPayload(Pixels);
    }
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        const FSensorTimingInfo* Own = CapturedTimings.Find(Frame);
        if (!Own || NotLanded.Contains(Frame)) { return false; }
        const FIntPoint Raster = GetFrameRaster(*Own);
        TArray<FLinearColor> Pixels;
        Pixels.Init(HdrPixel, Raster.X * Raster.Y);
        OutFrame = RealisticSensorsTests::MakeHdr16ReadbackFrame(Pixels, Raster.X, Raster.Y);
        OutTimingInfo = *Own;
        return true;
    }
};

/** What UTestQueuedDepthSensor, UTestQueuedFlowSensor and UTestQueuedThermalSensor share (UTestPolledRgbSensor's seams, for a sensor whose frame
 *  is an RGBA16f picture the test makes per pixel): the fake readback queue the test lands frames in, the raw poll's
 *  answer, the capture-time copies a capture may lose, and the gate that holds one frame's computing. A plain struct:
 *  the sensors have no common test base to put it in. */
struct FTestQueuedCapture
{
    FTestFakeReadbackQueue FakeQueue;
    /** The timing each frame was captured with, by frame. */
    TMap<int64, FSensorTimingInfo> CapturedTimings;
    /** Frame's landed pixel at index (row-major), before it is narrowed to the RGBA16f bytes the raw poll hands back.
     *  Set by the test. */
    TFunction<FLinearColor(int64 Frame, int32 Index)> PixelAt;
    /** The raster the pixels land at, when it is not the one the frame's camera says (a size written directly on a
     *  running sensor leaves its render target and its readback queue as they were), or when the sensor is no camera. */
    TOptional<FIntPoint> LandedRaster;
    /** Frames whose capture records the base's copy but not the sensor's own: its gather refuses them. */
    TSet<int64> LoseOwnCopyOf;
    /** A synchronous capture's frame is enqueued landed: FlushManagedReadbacks cannot reach a fake queue. */
    bool bSynchronousFlushLands = false;
    /** The frames gathered for the frame worker, in order. */
    TArray<int64> Gathered;
    /** The frame whose computing is held: it opens HoldStarted, then waits for HoldRelease without a bound (the
     *  test opens it). INDEX_NONE: none. */
    int64 HoldFrame = INDEX_NONE;
    FRSFrameWorkerGateRef HoldStarted = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    FRSFrameWorkerGateRef HoldRelease = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    /** The live-view payloads its deliveries uploaded, in order (UploadVisualizationPayload). */
    TArray<FSensorPayloadRef> Uploaded;

    /** Frame lands: the next capture's rendezvous exports it. */
    void Land(int64 Frame)
    {
        for (FReadbackEntrySnapshot& Entry : FakeQueue.Entries)
        {
            if (Entry.Frame == Frame) { Entry.bComplete = true; }
        }
    }

    /** CapturePasses: the frame in flight, its timing kept. */
    void Enqueue(const FSensorTimingInfo& TimingInfo)
    {
        CapturedTimings.Add(TimingInfo.FrameNumber, TimingInfo);
        FakeQueue.Add(TimingInfo.FrameNumber, /*bLanded*/ bSynchronousFlushLands && TimingInfo.bSynchronous);
    }

    /** PollAsyncRawFrameForFrame: PixelAt's picture at LandedRaster, or else at the raster the frame's camera says, with
     *  its capture's timing. */
    bool Poll(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) const
    {
        const FSensorTimingInfo* Own = CapturedTimings.Find(Frame);
        if (!Own || (!LandedRaster && !Own->CameraIntrinsics.IsSet()) || !PixelAt) { return false; }
        const int32 Width = LandedRaster ? LandedRaster->X : Own->CameraIntrinsics->ImageWidth;
        const int32 Height = LandedRaster ? LandedRaster->Y : Own->CameraIntrinsics->ImageHeight;
        TArray<FLinearColor> Pixels;
        Pixels.SetNumUninitialized(Width * Height);
        for (int32 i = 0; i < Pixels.Num(); ++i) { Pixels[i] = PixelAt(Frame, i); }
        OutFrame = RealisticSensorsTests::MakeHdr16ReadbackFrame(Pixels, Width, Height);
        OutTimingInfo = *Own;
        return true;
    }

    /** After the sensor's own GatherFrame: Frame noted, and its computing held when it is HoldFrame. */
    void NoteGathered(int64 Frame, FSensorFrameCompute& Compute)
    {
        Gathered.Add(Frame);
        if (Compute && Frame == HoldFrame)
        {
            // Gates only: the computing still touches nothing of the sensor (the frame worker's rule).
            Compute = [Inner = MoveTemp(Compute), Started = HoldStarted, Release = HoldRelease]() mutable
            {
                Started->Open();
                Release->WaitUnbounded();
                return Inner();
            };
        }
    }
};

/** FTestQueuedCapture for the cube: six fake face queues, landed together (Land) or not (FailFace). */
struct FTestQueuedFaces : FTestQueuedCapture
{
    static constexpr int32 NumFaces = 6;
    FTestFakeReadbackQueue FaceQueues[NumFaces];
    /** The raster every face lands at. */
    int32 LandedSide = 0;
    /** (face, frame) pairs whose poll finds nothing although the frame was decided. */
    TArray<TPair<int32, int64>> DoesNotPoll;
    /** (face, frame) pairs that poll with half their bytes. */
    TArray<TPair<int32, int64>> LandsShort;

    void Enqueue(const FSensorTimingInfo& TimingInfo)
    {
        CapturedTimings.Add(TimingInfo.FrameNumber, TimingInfo);
        for (FTestFakeReadbackQueue& Queue : FaceQueues)
        {
            Queue.Add(TimingInfo.FrameNumber, /*bLanded*/ bSynchronousFlushLands && TimingInfo.bSynchronous);
        }
    }

    /** Frame lands on all six faces. */
    void Land(int64 Frame)
    {
        for (FTestFakeReadbackQueue& Queue : FaceQueues)
        {
            for (FReadbackEntrySnapshot& Entry : Queue.Entries)
            {
                if (Entry.Frame == Frame) { Entry.bComplete = true; }
            }
        }
    }

    /** Frame's copy of one face failed. */
    void FailFace(int32 Face, int64 Frame)
    {
        for (FReadbackEntrySnapshot& Entry : FaceQueues[Face].Entries)
        {
            if (Entry.Frame == Frame) { Entry.bComplete = Entry.bFailed = true; }
        }
    }
};

/** A cube driven by the REAL capture, rendezvous, gather, frame worker and delivery, over FTestQueuedFaces' fake queues
 *  and raw poll: it renders nothing (RealisticSensors.CubeSensor.OnWorker.*). */
UCLASS()
class UTestQueuedCubeSensor : public USceneCaptureCubeSensor
{
    GENERATED_BODY()

public:
    FTestQueuedFaces Queued;

    const FReadbackRendezvous& GetRendezvous() const { return Pipeline.GetRendezvous(); }
    /** @return Whether the sensor's own store still holds Frame's capture-time copy. */
    bool HoldsOwnCopy(int64 Frame) const { return CapturedOutputs.Contains(Frame); }
    /** Every pixel of Frame's landed Face. */
    static FColor PixelOf(int32 Face, int64 Frame) { return FColor(10 * (Face + 1), static_cast<uint8>(Frame), 30, 0); }
    virtual void OnRecordingSessionEnded() override { Super::OnRecordingSessionEnded(); }   // public, as a camera sensor's

protected:
    virtual void CaptureFaces(const FSensorTimingInfo& TimingInfo) override { Queued.Enqueue(TimingInfo); }
    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override
    {
        for (int32 Face = 0; Face < FTestQueuedFaces::NumFaces; ++Face)
        {
            Out.Add(FReadbackQueueSlot{const_cast<FTestFakeReadbackQueue*>(&Queued.FaceQueues[Face]), FaceSlotName(Face), true});
        }
    }
    virtual void RecordFrameSettings(int64 Frame) override
    {
        if (Queued.LoseOwnCopyOf.Contains(Frame)) { return; }
        Super::RecordFrameSettings(Frame);
    }
    virtual FSensorAsyncReadback::EFramePollVerdict PollFaceForFrame(int32 Face, int64 Frame, FSensorReadbackFrame& OutFrame,
        FSensorTimingInfo& OutTimingInfo) override
    {
        const FSensorTimingInfo* Own = Queued.CapturedTimings.Find(Frame);
        if (!Own || Queued.DoesNotPoll.Contains(TPair<int32, int64>(Face, Frame))) { return FSensorAsyncReadback::EFramePollVerdict::Missed; }
        TArray<FColor> Pixels;
        Pixels.Init(PixelOf(Face, Frame), Queued.LandedSide * Queued.LandedSide);
        OutFrame = RealisticSensorsTests::MakeLdrReadbackFrame(Pixels, Queued.LandedSide, Queued.LandedSide);
        if (Queued.LandsShort.Contains(TPair<int32, int64>(Face, Frame))) { OutFrame.Bytes.SetNum(OutFrame.Bytes.Num() / 2); }
        OutTimingInfo = *Own;
        return FSensorAsyncReadback::EFramePollVerdict::Matched;
    }
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override
    {
        const bool bGathered = Super::GatherFrame(Frame, OutCompute);
        Queued.NoteGathered(Frame.Frame, OutCompute);
        return bGathered;
    }
};

/** A depth sensor driven by the REAL capture, rendezvous, gather, frame worker and delivery, over FTestQueuedCapture's
 *  fake readback queue ("image", required) and raw poll (RealisticSensors.Depth.OnWorker.*). */
UCLASS()
class UTestQueuedDepthSensor : public UDepthSensor
{
    GENERATED_BODY()

public:
    FTestQueuedCapture Queued;

    virtual bool IsAsyncReadbackEnabled() const override { return true; }
    const FReadbackRendezvous& GetRendezvous() const { return Pipeline.GetRendezvous(); }
    /** @return Whether the sensor's own store still holds Frame's capture-time copy. */
    bool HoldsOwnCopy(int64 Frame) const { return CapturedFrames.Contains(Frame); }

protected:
    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override
    {
        Out.Add(FReadbackQueueSlot{const_cast<FTestFakeReadbackQueue*>(&Queued.FakeQueue), TEXT("image"), true});
    }
    virtual bool EnqueuesBaseReadback() const override { return false; }
    virtual void CapturePasses(const FSensorTimingInfo& TimingInfo) override { Queued.Enqueue(TimingInfo); }
    virtual void RecordFrameSettings(int64 Frame) override
    {
        if (Queued.LoseOwnCopyOf.Contains(Frame)) { return; }
        Super::RecordFrameSettings(Frame);
    }
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override
    {
        const bool bGathered = Super::GatherFrame(Frame, OutCompute);
        Queued.NoteGathered(Frame.Frame, OutCompute);
        return bGathered;
    }
    virtual void UploadVisualizationPayload(const FSensorPayloadRef& Pixels) override
    {
        Queued.Uploaded.Add(Pixels);
        Super::UploadVisualizationPayload(Pixels);
    }
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        return Queued.Poll(Frame, OutFrame, OutTimingInfo);
    }
};

/** As UTestQueuedDepthSensor, an optical-flow sensor (RealisticSensors.OpticalFlow.OnWorker.*). */
UCLASS()
class UTestQueuedFlowSensor : public UOpticalFlowSensor
{
    GENERATED_BODY()

public:
    FTestQueuedCapture Queued;

    virtual bool IsAsyncReadbackEnabled() const override { return true; }
    const FReadbackRendezvous& GetRendezvous() const { return Pipeline.GetRendezvous(); }
    /** @return Whether the sensor's own store still holds Frame's capture-time copy. */
    bool HoldsOwnCopy(int64 Frame) const { return CapturedFrames.Contains(Frame); }

protected:
    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override
    {
        Out.Add(FReadbackQueueSlot{const_cast<FTestFakeReadbackQueue*>(&Queued.FakeQueue), TEXT("image"), true});
    }
    virtual bool EnqueuesBaseReadback() const override { return false; }
    virtual void CapturePasses(const FSensorTimingInfo& TimingInfo) override { Queued.Enqueue(TimingInfo); }
    virtual void RecordFrameSettings(int64 Frame) override
    {
        if (Queued.LoseOwnCopyOf.Contains(Frame)) { return; }
        Super::RecordFrameSettings(Frame);
    }
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override
    {
        const bool bGathered = Super::GatherFrame(Frame, OutCompute);
        Queued.NoteGathered(Frame.Frame, OutCompute);
        return bGathered;
    }
    virtual void UploadVisualizationPayload(const FSensorPayloadRef& Pixels) override
    {
        Queued.Uploaded.Add(Pixels);
        Super::UploadVisualizationPayload(Pixels);
    }
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        return Queued.Poll(Frame, OutFrame, OutTimingInfo);
    }
};

/** As UTestQueuedDepthSensor, a thermal sensor (RealisticSensors.Thermal.OnWorker.*), in the source mode Config says:
 *  Queued is the thermal pass in material mode and the base image in stencil mode. Material mode with a material-type
 *  output on also has the id pass's queue, whose frames land at their capture. The capture draws nothing (no
 *  CaptureBranchPass), so a frame's copy holds an empty render set. */
UCLASS()
class UTestQueuedThermalSensor : public UThermalSensor
{
    GENERATED_BODY()

public:
    FTestQueuedCapture Queued;
    /** Frame's id-pass pixel at index (row-major): the material-type id in R (RS::MaterialTypeId). */
    TFunction<FLinearColor(int64 Frame, int32 Index)> IdPixelAt = [](int64, int32 Index) { return FLinearColor(static_cast<float>(Index % 3), 0.0f, 0.0f, 1.0f); };
    /** The raster the id pass lands at, when it is not the thermal pass's. */
    TOptional<FIntPoint> LandedIdRaster;
    /** Frames whose id pass never reaches its queue. */
    TSet<int64> LoseIdPassOf;
    /** The thermal clock at a frame's capture, s, in place of the world's (a test world's stands). */
    TMap<int64, double> ThermalSecondsOf;

    virtual bool IsAsyncReadbackEnabled() const override { return true; }
    const FReadbackRendezvous& GetRendezvous() const { return Pipeline.GetRendezvous(); }
    /** @return Whether the sensor's own store still holds Frame's capture-time copy. */
    bool HoldsOwnCopy(int64 Frame) const { return CapturedFrames.Contains(Frame); }
    /** Change Frame's capture-time copy, captured and not gathered yet. */
    void EditOwnCopy(int64 Frame, TFunctionRef<void(FThermalFrameSettings&)> Edit) { EditCapturedFrame(Frame, Edit); }
    /** Frame's capture-time copy as RecordFrameSettings and PrepareCapture make it from the sensor and its world now,
     *  taken out of the store: for a test that runs RS::Thermal::ComputeFrame itself. */
    FThermalFrameSettings MakeOwnCopy(const FSensorTimingInfo& TimingInfo)
    {
        RecordFrameSettings(TimingInfo.FrameNumber);
        PrepareCapture(TimingInfo);
        FThermalFrameSettings Copy;
        CapturedFrames.Take(TimingInfo.FrameNumber, Copy);
        return Copy;
    }
    /** Start the read noise's stream at Seed. No frame may be in the worker. */
    void SeedNoise(int32 Seed) { FrameMemory->Noise.Initialize(Seed); }

protected:
    FTestFakeReadbackQueue FakeIdQueue;

    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override
    {
        const bool bMaterial = Config.SourceMode == EThermalSourceMode::Material;
        Out.Add(FReadbackQueueSlot{const_cast<FTestFakeReadbackQueue*>(&Queued.FakeQueue), bMaterial ? TEXT("thermal") : TEXT("image"), true});
        if (HasIdPass())
        {
            Out.Add(FReadbackQueueSlot{const_cast<FTestFakeReadbackQueue*>(&FakeIdQueue), TEXT("material_type"), false});
        }
    }
    virtual bool EnqueuesBaseReadback() const override { return false; }
    virtual void CapturePasses(const FSensorTimingInfo& TimingInfo) override
    {
        Queued.Enqueue(TimingInfo);
        if (HasIdPass() && !LoseIdPassOf.Contains(TimingInfo.FrameNumber)) { FakeIdQueue.Add(TimingInfo.FrameNumber, /*bLanded*/ true); }
    }
    virtual void RecordFrameSettings(int64 Frame) override
    {
        if (Queued.LoseOwnCopyOf.Contains(Frame)) { return; }
        Super::RecordFrameSettings(Frame);
    }
    virtual void PrepareCapture(const FSensorTimingInfo& TimingInfo) override
    {
        Super::PrepareCapture(TimingInfo);
        if (const double* Seconds = ThermalSecondsOf.Find(TimingInfo.FrameNumber))
        {
            EditCapturedFrame(TimingInfo.FrameNumber, [Seconds](FThermalFrameSettings& Copy) { Copy.ThermalSeconds = *Seconds; });
        }
    }
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override
    {
        const bool bGathered = Super::GatherFrame(Frame, OutCompute);
        Queued.NoteGathered(Frame.Frame, OutCompute);
        return bGathered;
    }
    virtual void UploadVisualizationPayload(const FSensorPayloadRef& Pixels) override
    {
        Queued.Uploaded.Add(Pixels);
        Super::UploadVisualizationPayload(Pixels);
    }
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        return Config.SourceMode == EThermalSourceMode::Stencil && Queued.Poll(Frame, OutFrame, OutTimingInfo);
    }
    virtual bool PollThermalPassForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        return Queued.Poll(Frame, OutFrame, OutTimingInfo);
    }
    virtual bool PollMaterialIdPassForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        FTestQueuedCapture Id;
        Id.CapturedTimings = Queued.CapturedTimings;
        Id.PixelAt = IdPixelAt;
        Id.LandedRaster = LandedIdRaster ? LandedIdRaster : Queued.LandedRaster;
        return Id.Poll(Frame, OutFrame, OutTimingInfo);
    }

private:
    bool HasIdPass() const { return Config.SourceMode == EThermalSourceMode::Material && WantsMaterialIdPass(); }
};

/** A real segmentation sensor (its own capture, the world's stencil loan around its renders) that notes, at each render
 *  of a capture, the live custom depth stencil of each watched primitive (-1 for one that is gone): what the world
 *  lent them for that render (RealisticSensors.Segmentation.Lookup.RealCaptureLendsEachByteAndReturnsTheRest). */
UCLASS()
class UTestStencilWatchSeg : public USemanticSegmentationSensor
{
    GENERATED_BODY()

public:
    TArray<TWeakObjectPtr<UPrimitiveComponent>> Watched;
    /** One entry per render, in order: the watched primitives' stencils, in Watched's order. */
    TArray<TArray<int32>> SeenAtRender;

protected:
    virtual void RenderCapturePass() override
    {
        TArray<int32>& Seen = SeenAtRender.AddDefaulted_GetRef();
        for (const TWeakObjectPtr<UPrimitiveComponent>& P : Watched)
        {
            Seen.Add(P.IsValid() ? P->CustomDepthStencilValue : -1);
        }
        Super::RenderCapturePass();
    }
};

/** A real segmentation sensor (its own capture, the world's stencil loan, its real readbacks, gather, join and delivery)
 *  that can make the two draws of a frame disagree on purpose (RS ADR-0052 decision 15): in the frames HideInFrames
 *  lists, the actor HideInSecondDraw is hidden for the capture's SECOND render only, the render thread told before
 *  that render and again after it (the throw-away probe's way: SetActorHiddenInGame, then
 *  UWorld::SendAllEndOfFrameUpdates, which flushes every dirty component: fine in a test). It keeps a copy of each
 *  frame's two landed pictures as they reach its gather (LandedFirst, LandedSecond: the bytes the join reads), can
 *  have a frame's draws joined unchecked (JoinUncheckedFrames: the frame's FSegFrameSettings::bDrawsChecked set false
 *  before its gather takes it, so the join runs as it did before that decision), and records each delivered frame's
 *  InstanceMismatchPixels (RealisticSensors.Segmentation.DrawsChecked.*). Nothing of the shipped sensor is replaced
 *  but through its existing virtuals. */
UCLASS()
class UTestSecondDrawHidingSeg : public USemanticSegmentationSensor
{
    GENERATED_BODY()

public:
    /** The actor hidden during the second render of each frame in HideInFrames. */
    TWeakObjectPtr<AActor> HideInSecondDraw;
    TSet<int64> HideInFrames;
    /** How many renders ran with HideInSecondDraw hidden (one per frame in HideInFrames that was drawn twice). */
    int32 RendersHidden = 0;
    /** Frames whose two draws are joined unchecked (bDrawsChecked false, set before the gather). */
    TSet<int64> JoinUncheckedFrames;
    /** Each frame's class pass (the first picture) and second picture, copied as they reached the gather, by frame. */
    TMap<int64, FSensorReadbackFrame> LandedFirst;
    TMap<int64, FSensorReadbackFrame> LandedSecond;
    /** Each delivered frame's InstanceMismatchPixels (its timing record at delivery), by frame. */
    TMap<int64, int32> DeliveredMismatch;

    virtual void CapturePasses(const FSensorTimingInfo& TimingInfo) override
    {
        RenderOfCapture = 0;
        CapturingFrame = TimingInfo.FrameNumber;
        Super::CapturePasses(TimingInfo);
    }

    /** @return Whether the drawn stencil material carries the token's marker (StencilMaterialWritesDepthToken). */
    bool MaterialWritesDepthTokenForTest() { return StencilMaterialWritesDepthToken(); }
    /** @return What the drawn stencil material's compiled shaders tell (StencilMaterialShaders). */
    ESegStencilShaders MaterialShadersForTest() const { return StencilMaterialShaders(); }
    /** @return The stencil material the renders draw with (applied at the start). */
    UMaterialInterface* DrawnStencilMaterialForTest() const { return AppliedStencilMaterial; }

protected:
    virtual void RenderCapturePass() override
    {
        AActor* Hidden = HideInSecondDraw.Get();
        const bool bHide = RenderOfCapture++ == 1 && Hidden && HideInFrames.Contains(CapturingFrame);
        if (bHide)
        {
            Hidden->SetActorHiddenInGame(true);
            GetWorld()->SendAllEndOfFrameUpdates();
            ++RendersHidden;
        }
        Super::RenderCapturePass();
        if (bHide)
        {
            Hidden->SetActorHiddenInGame(false);
            GetWorld()->SendAllEndOfFrameUpdates();
        }
    }
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        const bool bLanded = Super::PollAsyncRawFrameForFrame(Frame, OutFrame, OutTimingInfo);
        if (bLanded) { LandedFirst.Add(Frame, OutFrame); }
        return bLanded;
    }
    virtual bool PollInstancePassForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        const bool bLanded = Super::PollInstancePassForFrame(Frame, OutFrame, OutTimingInfo);
        if (bLanded) { LandedSecond.Add(Frame, OutFrame); }
        return bLanded;
    }
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override
    {
        FSegCapturedFrame Entry;
        if (JoinUncheckedFrames.Contains(Frame.Frame) && CapturedFrames.Take(Frame.Frame, Entry))
        {
            Entry.Settings.bDrawsChecked = false;
            CapturedFrames.Capture(Frame.Frame) = MoveTemp(Entry);
        }
        return Super::GatherFrame(Frame, OutCompute);
    }
    virtual void OnFrameDelivered(const FSensorFrameOutput& Output) override
    {
        DeliveredMismatch.Add(Output.Timing.FrameNumber, Output.Timing.InstanceMismatchPixels);
        Super::OnFrameDelivered(Output);
    }

private:
    int32 RenderOfCapture = 0;
    int64 CapturingFrame = INDEX_NONE;
};

/** A segmentation sensor whose readback queues are fakes the test lands frames in, as UTestPolledRgbSensor's,
 *  driven by the REAL capture, gather, frame worker and delivery: PerformCapture records the frame in flight (its
 *  settings and tables, RecordFrameSettings) and renders nothing; a later PerformCapture's rendezvous gathers it
 *  once the test lands it, and a later capture (or a flush) delivers it. Its class-pass poll hands back, at the
 *  raster the frame was captured at with that capture's timing, pixel i at StencilPattern[i % Num] (every pixel at
 *  ClassStencil when the pattern is empty), as RGBA16f bytes: with stencil draws, the low byte of each pixel's number.
 *  With bFakeInstancePass (set before InitializeSensor, with Config's stencil draws) it also has the second draw's
 *  "instance" queue, listed and filled as the real sensor lists and fills its own (RS ADR-0052: while its world draws
 *  twice, for a frame drawn twice): LandInstance lands a frame's second picture, whose pixel i holds HighAt(i) (the
 *  high byte), as RGBA32f bytes. Green and blue of both pictures hold the two-draw depth token (LowTokenAt, HighTokenAt:
 *  RS ADR-0052 decision 15), the same in both unless a test gives a pattern. It records which frames it gathered and
 *  which second-draw polls ran inside a gather, each delivered frame's mismatch count, holds one frame's computing at a
 *  gate, and records its live-view uploads (RealisticSensors.Segmentation.OnWorker.*,
 *  RealisticSensors.Segmentation.Lookup.*). */
UCLASS()
class UTestQueuedSegSensor : public USemanticSegmentationSensor
{
    GENERATED_BODY()

public:
    FTestFakeReadbackQueue FakeQueue;
    /** The second draw's "instance" queue, in the slot list only with bFakeInstancePass, while the world draws twice. */
    FTestFakeReadbackQueue FakeInstanceQueue;
    bool bFakeInstancePass = false;
    /** The timing each frame was captured with, by frame. */
    TMap<int64, FSensorTimingInfo> CapturedTimings;
    /** Every frame captured, in capture order (a frame number a later session reuses appears again). */
    TArray<int64> CapturedOrder;
    /** The raw stencil every pixel of a landed frame holds (StencilPattern empty). */
    uint8 ClassStencil = 7;
    /** The raw stencil of pixel i is StencilPattern[i % Num], when not empty. */
    TArray<uint8> StencilPattern;
    /** The high byte pixel i of a landed second picture holds: HighPattern[i % Num]; 0 when empty. */
    TArray<uint8> HighPattern;
    /** The two-draw depth token (green, blue: RS ADR-0052 decision 15) pixel i of a landed class pass holds:
     *  LowTokenPattern[i % Num]; DefaultToken when empty. Values exact in a half-float: the class pass lands as RGBA16f
     *  bytes, the second picture as RGBA32f. */
    TArray<FVector2f> LowTokenPattern;
    /** The token pixel i of a landed second picture holds: HighTokenPattern[i % Num]; DefaultToken when empty. */
    TArray<FVector2f> HighTokenPattern;
    /** The token of every pixel of both pictures when no pattern is given: the two draws AGREE by default. Not 0, so the
     *  compare meets a real token; exact in a half-float. */
    FVector2f DefaultToken = FVector2f(1.5f, 0.25f);
    /** Each delivered frame's InstanceMismatchPixels (its timing record at delivery), by frame. */
    TMap<int64, int32> DeliveredMismatch;
    /** What StencilMaterialShaders answers: under -nullrhi no material has a shader map, so the seam says it. False
     *  (the default): ReadsOnlyDepthAndStencil, as the shipped material compiled; true: ReadsMore, as the shipped
     *  material's debug view (it also reads the scene's colour). */
    bool bMaterialReadsSceneColour = false;
    /** Frames whose capture records the base's copy but not segmentation's tables and settings: its export
     *  refuses them. */
    TSet<int64> LoseTablesCopyOf;
    /** The frames gathered for the frame worker, in order. */
    TArray<int64> Gathered;
    /** The frames whose second picture was polled, and whether each poll ran inside that frame's gather. */
    TArray<int64> InstancePolled;
    TArray<bool> InstancePolledInGather;
    /** The frame whose computing is held (as UTestPolledRgbSensor's); INDEX_NONE: none. */
    int64 HoldFrame = INDEX_NONE;
    FRSFrameWorkerGateRef HoldStarted = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    FRSFrameWorkerGateRef HoldRelease = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    FRSFrameWorkerGateRef HoldFinished = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    /** The live-view payloads its deliveries uploaded, in order. */
    TArray<FSensorPayloadRef> Uploaded;
    /** A synchronous capture's frame is enqueued landed: FlushManagedReadbacks cannot reach a fake queue. */
    bool bSynchronousFlushLands = false;

    virtual bool IsAsyncReadbackEnabled() const override { return true; }

    const FReadbackRendezvous& GetRendezvous() const { return Pipeline.GetRendezvous(); }

    /** The raw stencil pixel i of a landed class pass holds. */
    uint8 StencilAt(int32 i) const { return StencilPattern.Num() > 0 ? StencilPattern[i % StencilPattern.Num()] : ClassStencil; }

    /** The high byte pixel i of a landed second picture holds. */
    uint8 HighAt(int32 i) const { return HighPattern.Num() > 0 ? HighPattern[i % HighPattern.Num()] : 0; }

    /** The depth token pixel i of a landed class pass holds. */
    FVector2f LowTokenAt(int32 i) const { return LowTokenPattern.Num() > 0 ? LowTokenPattern[i % LowTokenPattern.Num()] : DefaultToken; }

    /** The depth token pixel i of a landed second picture holds. */
    FVector2f HighTokenAt(int32 i) const { return HighTokenPattern.Num() > 0 ? HighTokenPattern[i % HighTokenPattern.Num()] : DefaultToken; }

    /** Do the two pictures' tokens at pixel i differ, as the join compares them (RS ADR-0052 decision 15): by the bits
     *  of green and blue as they land, the class pass's narrowed to a half and widened back (AsLandedHdr16), the second
     *  picture's exact. A not-a-number against a number differs; one not-a-number pattern on both sides does not. */
    bool TokensDisagreeAt(int32 i) const
    {
        const FVector2f LowToken = LowTokenAt(i);
        const FLinearColor L = RealisticSensorsTests::AsLandedHdr16(FLinearColor(0.0f, LowToken.X, LowToken.Y, 1.0f));
        const FVector2f H = HighTokenAt(i);
        return BitCast<uint32>(L.G) != BitCast<uint32>(H.X) || BitCast<uint32>(L.B) != BitCast<uint32>(H.Y);
    }

    /** The session_stats object the sensor's next sensor_config.json would write (SessionStatsToJson, not final). */
    TSharedRef<FJsonObject> SessionStatsForTest() const { return SessionStatsToJson(/*bFinal*/ false); }

    /** @return Whether the stencil material writes the two-draw depth token (StencilMaterialWritesDepthToken). */
    bool MaterialWritesDepthTokenForTest() { return StencilMaterialWritesDepthToken(); }

    /** The real second-draw readback queue the sensor made at its start (the fake one stands in for it in the slots).
     *  @return The queue; null when the sensor made none. */
    const FSensorAsyncReadback* GetSecondDrawQueue() const { return InstanceAsyncReadback.Get(); }

    /** Set the palette colour of every class (the start builds them from the world's data asset).
     *  @param Color  The colour of a class. */
    void SetClassColors(TFunctionRef<FColor(int32)> Color) { for (int32 i = 0; i < 256; ++i) { ClassColorLUT[i] = Color(i); } }

    /** The landed frame's instance tables (what a capture of it recorded), for a test that reads them. */
    TSharedPtr<const FRsInstanceTables> RecordedInstanceTables(int64 Frame) const
    {
        const FSegCapturedFrame* Entry = CapturedFrames.Find(Frame);
        return Entry ? Entry->Tables.InstanceTables : nullptr;
    }

    /** Frame's class pass lands: the next capture's rendezvous gathers it. */
    void Land(int64 Frame)
    {
        for (FReadbackEntrySnapshot& Entry : FakeQueue.Entries)
        {
            if (Entry.Frame == Frame) { Entry.bComplete = true; }
        }
    }

    /** Frame's second picture lands. */
    void LandInstance(int64 Frame)
    {
        for (FReadbackEntrySnapshot& Entry : FakeInstanceQueue.Entries)
        {
            if (Entry.Frame == Frame) { Entry.bComplete = true; }
        }
    }

    /** @return Whether segmentation's own store (CapturedFrames) still holds Frame's capture-time tables and settings. */
    bool HoldsCapturedFrame(int64 Frame) const { return CapturedFrames.Contains(Frame); }

    virtual void CapturePasses(const FSensorTimingInfo& TimingInfo) override
    {
        CapturedTimings.Add(TimingInfo.FrameNumber, TimingInfo);
        CapturedOrder.Add(TimingInfo.FrameNumber);
        const bool bLanded = bSynchronousFlushLands && TimingInfo.bSynchronous;
        FakeQueue.Add(TimingInfo.FrameNumber, bLanded);
        if (bFakeInstancePass && FrameDrawsTwice(TimingInfo.FrameNumber))
        {
            FakeInstanceQueue.Add(TimingInfo.FrameNumber, bLanded);   // as the real capture enqueues its second draw
        }
    }

protected:
    virtual void RecordFrameSettings(int64 Frame) override
    {
        if (LoseTablesCopyOf.Contains(Frame)) { return; }
        Super::RecordFrameSettings(Frame);
    }
    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override
    {
        Out.Add(FReadbackQueueSlot{const_cast<FTestFakeReadbackQueue*>(&FakeQueue), TEXT("class"), true});
        if (bFakeInstancePass && DrawsTwiceNow())
        {
            Out.Add(MakeSecondDrawSlot(const_cast<FTestFakeReadbackQueue*>(&FakeInstanceQueue)));
        }
    }
    virtual bool EnqueuesBaseReadback() const override { return false; }
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override
    {
        Gathered.Add(Frame.Frame);
        bInGather = true;
        const bool bGathered = Super::GatherFrame(Frame, OutCompute);
        bInGather = false;
        if (OutCompute && Frame.Frame == HoldFrame)
        {
            OutCompute = [Inner = MoveTemp(OutCompute), Started = HoldStarted, Release = HoldRelease,
                Finished = HoldFinished]() mutable
            {
                Started->Open();
                Release->WaitUnbounded();
                FSensorFrameOutput Output = Inner();
                Finished->Open();
                return Output;
            };
        }
        return bGathered;
    }
    virtual void UploadVisualizationPayload(const FSensorPayloadRef& Pixels) override
    {
        Uploaded.Add(Pixels);
        Super::UploadVisualizationPayload(Pixels);
    }
    virtual bool PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        const FSensorTimingInfo* Own = CapturedTimings.Find(Frame);
        if (!Own) { return false; }
        const FIntPoint Raster = GetFrameRaster(*Own);
        TArray<FLinearColor> Pixels;
        Pixels.SetNumUninitialized(Raster.X * Raster.Y);
        for (int32 i = 0; i < Pixels.Num(); ++i)
        {
            const FVector2f Token = LowTokenAt(i);
            Pixels[i] = FLinearColor(static_cast<float>(StencilAt(i)) / 255.0f, Token.X, Token.Y, 1.0f);
        }
        OutFrame = RealisticSensorsTests::MakeHdr16ReadbackFrame(Pixels, Raster.X, Raster.Y);
        OutTimingInfo = *Own;
        return true;
    }
    virtual bool PollInstancePassForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo) override
    {
        InstancePolled.Add(Frame);
        InstancePolledInGather.Add(bInGather);
        const FSensorTimingInfo* Own = CapturedTimings.Find(Frame);
        const FReadbackEntrySnapshot* Entry = FakeInstanceQueue.Entries.FindByPredicate(
            [Frame](const FReadbackEntrySnapshot& E) { return E.Frame == Frame && E.bComplete; });
        if (!Own || !Entry) { return false; }
        const FIntPoint Raster = GetFrameRaster(*Own);
        TArray<FLinearColor> Pixels;
        Pixels.SetNumUninitialized(Raster.X * Raster.Y);
        for (int32 i = 0; i < Pixels.Num(); ++i)
        {
            const FVector2f Token = HighTokenAt(i);
            Pixels[i] = FLinearColor(static_cast<float>(HighAt(i)) / 255.0f, Token.X, Token.Y, 1.0f);
        }
        OutFrame = RealisticSensorsTests::MakeHdr32ReadbackFrame(Pixels, Raster.X, Raster.Y);
        OutTimingInfo = *Own;
        return true;
    }
    virtual void OnFrameDelivered(const FSensorFrameOutput& Output) override
    {
        DeliveredMismatch.Add(Output.Timing.FrameNumber, Output.Timing.InstanceMismatchPixels);
        Super::OnFrameDelivered(Output);
    }
    virtual ESegStencilShaders StencilMaterialShaders() const override
    {
        return bMaterialReadsSceneColour ? ESegStencilShaders::ReadsMore : ESegStencilShaders::ReadsOnlyDepthAndStencil;
    }

private:
    bool bInGather = false;
};
