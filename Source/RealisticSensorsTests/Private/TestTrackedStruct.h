// A native struct for the PropertyTracker key test: a bool field whose display name ("X") and
// FName ("bX") differ, so a key taken from editor-only metadata cannot pass.
#pragma once

#include "CoreMinimal.h"
#include "TestTrackedStruct.generated.h"

USTRUCT()
struct FRsTestTrackedStruct
{
    GENERATED_BODY()

    UPROPERTY()
    bool bX = true;

    UPROPERTY()
    float MaxSpeed = 3.5f;
};
