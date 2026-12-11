// Minimal USensorBase subclass used by automation tests.
// Records lifecycle calls (Initialize/Capture/Shutdown) so tests can assert on them
// without involving any concrete sensor's GPU/render-target machinery.
#pragma once

#include "CoreMinimal.h"
#include "Core/SensorBase.h"
#include "HAL/PlatformProcess.h"
#include "TestSensor.generated.h"

UCLASS()
class UTestSensor : public USensorBase
{
    GENERATED_BODY()

public:
    // Lifecycle counters — tests inspect these instead of GPU/file output.
    int32 InitializeCount = 0;
    int32 ShutdownCount = 0;
    int32 CaptureCount = 0;
    /** OnRecordingSessionEnded calls: a session must be closed by exactly one owner. */
    int32 SessionEndedCount = 0;
    /** OnRecordingSessionStarted calls (a session opened on an already initialized sensor, or by its driver). */
    int32 SessionStartedCount = 0;
    /** FlushDeferredMetadata calls. */
    int32 FlushMetadataCount = 0;
    /** FlushMetadataCount when the last capture ran: was the metadata flushed before it? */
    int32 FlushCountAtLastCapture = 0;
    /** RescannedActors.Num() at the last FlushDeferredMetadata and at the last capture: did the
     *  rescans come first? */
    int32 RescansSeenAtLastFlush = 0;
    int32 RescansSeenAtLastCapture = 0;
    /** Run inside each capture, after it was counted (a capture that asks for another one). */
    TFunction<void()> OnCapture;
    /** Run at the start of InitializeSensor, before the base runs (what a sensor sees while it initializes). */
    TFunction<void()> OnBeforeInitialize;
    /** Run inside OnRecordingSessionEnded, after it was counted (what a sensor sees while it closes). */
    TFunction<void()> OnSessionEnded;
    /** Every SetFrameCounter value this sensor was given (its driver resets its own frame counter
     *  when a session reuses it), in order. */
    TArray<int64> FrameCounterSets;

    virtual void SetFrameCounter(int64 NewValue) override { FrameCounterSets.Add(NewValue); }
    FSensorTimingInfo LastObservedTimingInfo;
    /** Every timing this sensor was captured with, in order. */
    TArray<FSensorTimingInfo> ObservedTimings;
    /** Export the base class's frame metadata on each capture (an instant sensor's file). */
    bool bExportMetadataOnCapture = false;
    /** Block this long inside each capture (a capture with a known minimum wall cost). */
    float CaptureSleepSeconds = 0.0f;
    /** Lifecycle dispatches received, in order (identity only: a removed actor is going away). */
    TArray<const AActor*> RescannedActors;
    TArray<const AActor*> RemovedActors;
    /** Whole-world Rescan() calls (rescan_world / rescan_controller / rescan_sensor). */
    int32 RescanCount = 0;

    virtual void RescanActor(AActor* Actor) override { RescannedActors.Add(Actor); }
    virtual void Rescan() override { ++RescanCount; }
    /** Run inside OnActorRemoved, after it was counted (what the world looks like while a sensor is told). */
    TFunction<void(AActor*)> OnRemoved;
    virtual void OnActorRemoved(AActor* Actor) override
    {
        RemovedActors.Add(Actor);
        if (OnRemoved)
        {
            OnRemoved(Actor);
        }
    }

    /** InitializeSensor does nothing: the sensor stays uninitialized (an initialization that fails). */
    bool bInitializeFails = false;

    virtual void InitializeSensor() override
    {
        if (OnBeforeInitialize)
        {
            OnBeforeInitialize();
        }
        if (bInitializeFails)
        {
            return;
        }
        Super::InitializeSensor();
        ++InitializeCount;
    }

    virtual void OnRecordingSessionStarted() override
    {
        Super::OnRecordingSessionStarted();
        ++SessionStartedCount;
    }

    virtual void OnRecordingSessionEnded() override
    {
        Super::OnRecordingSessionEnded();
        ++SessionEndedCount;
        if (OnSessionEnded)
        {
            OnSessionEnded();
        }
    }

    virtual void FlushDeferredMetadata() override
    {
        ++FlushMetadataCount;
        RescansSeenAtLastFlush = RescannedActors.Num();
    }

    virtual ESensorType GetSensorType() const override { return ESensorType::Custom; }

protected:
    virtual void TeardownSensor() override
    {
        Super::TeardownSensor();
        ++ShutdownCount;
    }

    virtual bool ProcessCapture(const FSensorTimingInfo& TimingInfo) override
    {
        ++CaptureCount;
        FlushCountAtLastCapture = FlushMetadataCount;
        RescansSeenAtLastCapture = RescannedActors.Num();
        if (OnCapture)
        {
            OnCapture();
        }
        if (CaptureSleepSeconds > 0.0f)
        {
            FPlatformProcess::Sleep(CaptureSleepSeconds);
        }
        LastObservedTimingInfo = TimingInfo;
        ObservedTimings.Add(TimingInfo);
        if (bExportMetadataOnCapture)
        {
            ExportFrameMetadata(TimingInfo, {});
        }
        return true;
    }
};
