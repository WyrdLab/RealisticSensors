// A property tracker that sets one value at every build and counts its gathers: the context tests'
// project tracker (RS ADR-0047 decision 2: a tracker named `rs` is refused, one under another name is
// written unchanged beside `rs`).
#pragma once

#include "CoreMinimal.h"
#include "Control/PropertyTrackerActor.h"
#include "TestContextTracker.generated.h"

UCLASS()
class ATestContextTracker : public APropertyTrackerActor
{
    GENERATED_BODY()

public:
    /** How often the subsystem asked it for its values. */
    int32 GatherCalls = 0;

    virtual void GatherTrackedValues_Implementation() override
    {
        ++GatherCalls;
        SetTrackedInt(TEXT("speed"), 7);
    }
};
