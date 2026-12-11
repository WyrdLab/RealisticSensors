// A UObject that owns a frame worker as a sensor will (a member): the frame worker tests destroy it by
// garbage collection with frames in flight (Core.FrameWorker.OwnerDestroyedMidFlight). Also the gates the
// frame worker tests hold frames with, and FSensorFrameWorker's automation fence (FRSFrameWorkerTestAccess),
// shared with the camera sensor tests that drive a sensor's worker.
#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "Core/SensorFrameWorker.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "TestFrameWorkerOwner.generated.h"

/** A gate any thread can open or wait on; shared by reference so a late frame never outlives it. */
struct FRSFrameWorkerGate
{
    FEvent* Event = FPlatformProcess::GetSynchEventFromPool(/*bIsManualReset*/ true);

    ~FRSFrameWorkerGate() { FPlatformProcess::ReturnSynchEventToPool(Event); }

    void Open() { Event->Trigger(); }

    /** @return true when the gate opened within Seconds. */
    bool Wait(double Seconds) { return Event->Wait(FTimespan::FromSeconds(Seconds)); }

    /** Wait until the gate opens, with no bound: for a frame a test holds, which the test (or its scope's
     *  exit) always opens. */
    void WaitUnbounded() { Event->Wait(); }

    /** @return true when the gate is open now. */
    bool IsOpen() { return Event->Wait(0); }
};

using FRSFrameWorkerGateRef = TSharedRef<FRSFrameWorkerGate, ESPMode::ThreadSafe>;

/** FSensorFrameWorker's automation fence (its friend). */
struct FRSFrameWorkerTestAccess
{
    /** @return true while the game thread is blocked in Worker's WaitForOldest or Flush. */
    static bool IsGameThreadWaiting(const FSensorFrameWorker& Worker) { return Worker.IsGameThreadWaiting(); }

    /** @return true when every frame in flight in Worker has finished computing (none queued or running). */
    static bool AreAllFinished(const FSensorFrameWorker& Worker) { return Worker.AreAllFinished(); }

    /** Leave Worker's frame-finished signal set with no frame finishing: the state a pool thread's signal
     *  leaves when it comes after the game thread was already woken by an earlier frame's. */
    static void LeaveStaleWake(const FSensorFrameWorker& Worker) { Worker.SignalFrameFinishedForTest(); }

    /** Destroy the pool and let the next submit create it again, with rs.FrameWorker.Threads as it is then. */
    static void RecreatePool() { FSensorFrameWorker::DestroyPool(/*bAllowRecreate*/ true); }

    /** @return Pools created in this process. */
    static int32 PoolCreations() { return FSensorFrameWorker::GetPoolCreationCount(); }

    /**
     * Block until every frame in Worker has finished computing, polling (the condition is the mechanism),
     * at most Seconds.
     * @return false when some frame had not finished by then.
     */
    static bool WaitUntilAllFinished(const FSensorFrameWorker& Worker, double Seconds)
    {
        const double GiveUp = FPlatformTime::Seconds() + Seconds;
        while (!AreAllFinished(Worker))
        {
            if (FPlatformTime::Seconds() >= GiveUp) { return false; }
            FPlatformProcess::Sleep(0.001f);
        }
        return true;
    }
};

/** Opens its gate when the LAST holder of it is destroyed: a moved-from copy holds none. */
struct FRSFrameWorkerFreedProbe
{
    FRSFrameWorkerFreedProbe() = default;
    explicit FRSFrameWorkerFreedProbe(const FRSFrameWorkerGateRef& InOnFreed) : OnFreed(InOnFreed) {}
    FRSFrameWorkerFreedProbe(FRSFrameWorkerFreedProbe&&) = default;
    FRSFrameWorkerFreedProbe& operator=(FRSFrameWorkerFreedProbe&&) = default;
    FRSFrameWorkerFreedProbe(const FRSFrameWorkerFreedProbe&) = delete;
    FRSFrameWorkerFreedProbe& operator=(const FRSFrameWorkerFreedProbe&) = delete;

    ~FRSFrameWorkerFreedProbe()
    {
        if (OnFreed.IsValid())
        {
            OnFreed->Open();
        }
    }

    TSharedPtr<FRSFrameWorkerGate, ESPMode::ThreadSafe> OnFreed;
};

UCLASS()
class URSFrameWorkerTestOwner : public UObject
{
    GENERATED_BODY()

public:
    /** A frame's result is a probe: the test sees when it is freed. */
    TSensorFrameWorker<FRSFrameWorkerFreedProbe> Worker;
};
