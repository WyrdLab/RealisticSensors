// What the tests' IDVSEventGenerator fakes share (Phase 1 review 1.2-F21): a generator that renders
// nothing is always initialized and available, ignores config updates and reports empty stats unless
// it overrides that; it builds its batches and answers GetOldestPendingFrame the same way.
// The fakes themselves stay in their tests, because each behaves differently, and that behaviour is
// what its test is about: SensorSinkTests' FSinkTestDvsGenerator (latency 1, two events per frame),
// SensorCaptureTimeTests' FWindowRecordingGenerator (no latency, records each window, can refuse a
// frame), DVSSynchronousCaptureTests' FLatentGenerator (latency 2, can lose a frame) and
// FOutOfOrderGenerator (hands back frames in the order the test marks them ready).
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/DVS/DVSEventGenerator.h"

namespace RealisticSensorsTests
{
    class FTestDvsGeneratorBase : public IDVSEventGenerator
    {
    public:
        virtual bool Initialize(int32, int32, const FDVSConfig&) override { return true; }
        virtual void Shutdown() override {}
        virtual bool IsInitialized() const override { return true; }
        virtual bool IsAvailable() const override { return true; }
        virtual void UpdateConfig(const FDVSConfig&) override {}
        virtual FDVSPipelineStats GetStats() const override { return FDVSPipelineStats(); }
        /** What HasRoomForFrame answers: true (room) unless a test says the queue is full. */
        bool bHasRoom = true;
        virtual bool HasRoomForFrame(UTextureRenderTarget2D*, int64, int64, bool) override { return bHasRoom; }
        /** What GetRoomWaitStats answers: none unless a fake counts the waits it stands for. */
        FDVSRoomWaitStats RoomWaits;
        virtual FDVSRoomWaitStats GetRoomWaitStats() const override { return RoomWaits; }

    protected:
        /** A new batch for one submitted frame, appended to Batches, with no events yet. */
        static FDVSEventBatch& AddBatch(TArray<FDVSEventBatch>& Batches, int64 FrameNumber, int64 CaptureStartNs,
            int64 CaptureEndNs, const FTransform& CaptureTransform, int32 Width, int32 Height)
        {
            FDVSEventBatch& B = Batches.AddDefaulted_GetRef();
            B.FrameNumber = FrameNumber;
            B.CaptureStartNs = CaptureStartNs;
            B.CaptureEndNs = CaptureEndNs;
            B.CaptureTransform = CaptureTransform;
            B.ImageWidth = Width;
            B.ImageHeight = Height;
            return B;
        }

        /** The lowest frame number among Batches; INDEX_NONE when there are none. */
        static int64 OldestFrameOf(const TArray<FDVSEventBatch>& Batches)
        {
            int64 Oldest = INDEX_NONE;
            for (const FDVSEventBatch& B : Batches) { Oldest = Oldest == INDEX_NONE ? B.FrameNumber : FMath::Min(Oldest, B.FrameNumber); }
            return Oldest;
        }
    };
}
