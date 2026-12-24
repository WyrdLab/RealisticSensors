// The smallest sensor on the shared frame pipeline (FSensorFramePipeline) that is a USensorBase and not a camera sensor:
// for the checks that hold the pipeline itself, without a camera's targets, passes and settings
// (RealisticSensors.FramePipeline.*). A frame is one flat 8-bit image per output, whose value was copied at the capture.
#pragma once

#include "CoreMinimal.h"
#include "Core/SensorBase.h"
#include "Core/SensorFramePipeline.h"
#include "Core/SensorMetadata.h"
#include "Core/SensorOutputTypes.h"
#include "TestPolledSensors.h"
#include "TestPipelineSensor.generated.h"

/** Its frames come from FTestQueuedCapture's fake readback queue and raw poll, or (bHandsOverItself) from no queue at
 *  all: the sensor then gathers each frame inside its capture and hands the computing over, as a sensor whose data is
 *  no picture does (a LiDAR's traces). Everything after that is the pipeline's. */
UCLASS()
class UTestPipelineSensor : public USensorBase, public ISensorFrameSource
{
    GENERATED_BODY()

public:
    FTestQueuedCapture Queued;
    /** Lists no readback queue and hands each frame over itself (TakeFrameSettings, SubmitFrameCompute). */
    bool bHandsOverItself = false;
    TArray<FImageOutputConfig> Outputs;
    /** Every pixel of a frame captured now: copied at the capture into the sensor's own store. */
    uint8 Value = 1;
    int64 FramesExported = 0;

    const FReadbackRendezvous& GetRendezvous() const { return Pipeline.GetRendezvous(); }
    FSensorFramePipeline& GetFramePipelineForTest() { return Pipeline; }
    const FSensorFramePipeline& GetFramePipelineForTest() const { return Pipeline; }
    /** @return Whether the sensor's own store still holds Frame's capture-time copy. */
    bool HoldsOwnCopy(int64 Frame) const { return CapturedValues.Contains(Frame); }

    virtual void SetSessionBacklogPolicy(ESensorBacklogPolicy Policy) override { Pipeline.SetBacklogPolicy(Policy); }
    virtual ESensorBacklogPolicy GetSessionBacklogPolicy() const override { return Pipeline.GetBacklogPolicy(); }
    virtual int64 GetFramesDroppedByBacklogPolicy() const override { return Pipeline.GetFramesDroppedByPolicy(); }

    virtual void OnRecordingSessionStarted() override
    {
        Pipeline.FlushFrameWorker();
        Super::OnRecordingSessionStarted();
    }
    virtual void OnRecordingSessionEnded() override
    {
        if (!bIsInitialized) { return; }
        {
            FScopedExportAccount ExportScope(Pipeline.GetRendezvous().GetExportAccount());
            Pipeline.DrainReadbacks(LastTimingInfo);
            Pipeline.FlushFrameWorker(/*bRoomPerFrame*/ true);
        }
        Pipeline.LogSessionEnd();
        Super::OnRecordingSessionEnded();
    }

protected:
    virtual void TeardownSensor() override
    {
        Pipeline.FlushFrameWorker();
        Super::TeardownSensor();
    }
    virtual void ResetSessionStats() override
    {
        Super::ResetSessionStats();
        Pipeline.ResetSession();
    }
    virtual TSharedRef<FJsonObject> SessionStatsToJson() const override { return Pipeline.SessionStatsToJson(bSessionStatsFinal); }

    /** One capture, as SensorFramePipeline.h lists it. */
    virtual bool ProcessCapture(const FSensorTimingInfo& TimingInfo) override
    {
        FScopedExportAccount ExportScope(Pipeline.GetRendezvous().GetExportAccount());
        Pipeline.CollectFinishedFrames();
        Pipeline.MakeRoomForCapture(TimingInfo);
        Pipeline.RecordFrame(TimingInfo.FrameNumber);
        bool bExported = false;
        if (bHandsOverItself)
        {
            bExported = HandOver(TimingInfo);
        }
        else
        {
            Queued.Enqueue(TimingInfo);
            bExported = Pipeline.ExportReady(TimingInfo) > 0;
        }
        if (TimingInfo.bSynchronous) { Pipeline.FlushFrameWorker(); }
        return bExported;
    }

    // ISensorFrameSource
    virtual const TCHAR* GetFrameSourceClass() const override { return TEXT("TestPipelineSensor"); }
    virtual FString GetFrameSourceName() const override { return GetSensorName(); }
    virtual void GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const override
    {
        if (!bHandsOverItself)
        {
            Out.Add(FReadbackQueueSlot{const_cast<FTestFakeReadbackQueue*>(&Queued.FakeQueue), TEXT("image"), true});
        }
    }
    virtual FSensorFrameSettings MakeFrameSettings() override { return FSensorFrameSettings::FromSensor(*this); }
    virtual void RecordFrameSettings(int64 Frame) override
    {
        CapturedValues.Capture(Frame) = Value;
        if (Queued.LoseOwnCopyOf.Contains(Frame))   // here the PIPELINE's copy, made just before
        {
            FSensorFrameSettings Lost;
            Pipeline.TakeFrameSettings(Frame, Lost, /*bKeepSettings*/ false);
        }
    }
    virtual void ReleaseFrameSettings(int64 Frame) override
    {
        uint8 Released = 0;
        CapturedValues.Take(Frame, Released);
    }
    virtual bool GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute) override
    {
        FSensorReadbackFrame Raw;
        FSensorTimingInfo Timing;
        uint8 Own = 0;
        if (!Queued.Poll(Frame.Frame, Raw, Timing) || !CapturedValues.Take(Frame.Frame, Own)) { return false; }
        OutCompute = MakeCompute(Timing, FIntPoint(Raw.Width, Raw.Height), Own);
        Queued.NoteGathered(Frame.Frame, OutCompute);
        return true;
    }
    virtual void DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles) override
    {
        Pipeline.EmitFrameMetadata(Output.Timing, OutputFiles,
            [this, &Output](FSensorMetadataBuilder& Builder) { PopulateFrameMetadata(Output.Timing, Builder); });
    }
    virtual void OnFrameDelivered(const FSensorFrameOutput& Output) override { ++FramesExported; }

private:
    /** Frame's computing: each output's image, a flat picture of InValue. */
    FSensorFrameCompute MakeCompute(const FSensorTimingInfo& Timing, FIntPoint Raster, uint8 InValue) const
    {
        return [Timing, Raster, InValue, Images = Outputs]()
        {
            FSensorFrameOutput Out;
            Out.Timing = Timing;
            for (const FImageOutputConfig& Image : Images)
            {
                TArray<FColor> Pixels;
                Pixels.Init(FColor(InValue, InValue, InValue), Raster.X * Raster.Y);
                FSensorFrameRecord& Record = Out.Records.Emplace_GetRef(FSensorPayload::MakeLdr(MoveTemp(Pixels)));
                Record.Channel = Image.Subfolder;
                Record.Extension = TEXT("png");
                Record.Encoding = ESensorPixelEncoding::Bgra8Color;
                Record.Raster = Raster;
            }
            return Out;
        };
    }

    /** This capture's frame, gathered here and now and handed to the frame worker: no readback queue holds it. */
    bool HandOver(const FSensorTimingInfo& TimingInfo)
    {
        const int64 Frame = TimingInfo.FrameNumber;
        FSensorFrameSettings Settings;
        uint8 Own = 0;
        if (!Pipeline.TakeFrameSettings(Frame, Settings, /*bKeepSettings*/ false) || !CapturedValues.Take(Frame, Own)) { return false; }
        FSensorFrameCompute Compute = MakeCompute(TimingInfo, FIntPoint(2, 2), Own);
        Queued.NoteGathered(Frame, Compute);
        if (!Pipeline.SubmitFrameCompute(Frame, MoveTemp(Settings), MoveTemp(Compute))) { return false; }
        Pipeline.GetRendezvous().NoteExportedWithoutQueues(1, /*bAtSessionEnd*/ false);
        return true;
    }

    TCapturedFrameStore<uint8> CapturedValues{2 * FSensorAsyncReadback::MaxPendingRequests};
    FSensorFramePipeline Pipeline{*this};
};
