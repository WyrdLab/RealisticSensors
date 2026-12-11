// A UObject bound to USensorController's dynamic delegates (they take UFUNCTIONs only): it writes
// down what each broadcast carried and can run a test's code inside the handler.
#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "Control/SensorController.h"
#include "TestControllerListener.generated.h"

UCLASS()
class UTestControllerListener : public UObject
{
    GENERATED_BODY()

public:
    /** OnCaptureComplete: the record's frame number, and the controller's GetCurrentFrameNumber() inside the handler. */
    TArray<int64> CompletedFrames;
    TArray<int64> CounterInsideHandler;
    /** OnStateChanged: bIsCapturing of each broadcast, in order. */
    TArray<bool> StateChanges;
    /** Run inside HandleCaptureComplete, after it recorded. */
    TFunction<void()> OnCaptureCompleteCode;

    void Listen(USensorController* InController)
    {
        Controller = InController;
        InController->OnCaptureComplete.AddDynamic(this, &UTestControllerListener::HandleCaptureComplete);
        InController->OnStateChanged.AddDynamic(this, &UTestControllerListener::HandleStateChanged);
    }

    UFUNCTION()
    void HandleCaptureComplete(const FSensorTimingInfo& TimingInfo)
    {
        CompletedFrames.Add(TimingInfo.FrameNumber);
        CounterInsideHandler.Add(Controller ? Controller->GetCurrentFrameNumber() : -1);
        if (OnCaptureCompleteCode)
        {
            OnCaptureCompleteCode();
        }
    }

    UFUNCTION()
    void HandleStateChanged(USensorController* InController, bool bIsCapturing)
    {
        StateChanges.Add(bIsCapturing);
    }

private:
    UPROPERTY()
    TObjectPtr<USensorController> Controller;
};
