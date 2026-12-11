// A stub IRSControllableActor for the set_actor_target / get_movement_state RPC tests.
// Records what the RPC forwarded and answers GetMovementState from fields the test sets, so
// the test proves the RPC's DISPATCH and wire shape — the motion belongs to the implementation
// (the thermal host project's mover pawn has its own tests).
#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "GameFramework/Actor.h"
#include "Control/RSControllableActor.h"
#include "TestControllableActor.generated.h"

UCLASS()
class ATestControllableActor : public AActor, public IRSControllableActor
{
    GENERATED_BODY()

public:
    ATestControllableActor()
    {
        // A root, so the actor HAS a rotation for "rotation_pyr omitted keeps the current one".
        RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
    }

    // What the last SetTarget received.
    FTransform LastPose;
    float LastSpeed = 0.0f;
    float LastTolerance = -1.0f;
    int32 SetTargetCalls = 0;

    /** When true, SetTarget refuses (returns 0) — the implementation-refusal path. */
    bool bRefuse = false;

    /** Returned verbatim by GetMovementState. */
    FRSMovementState State;

    virtual int64 SetTarget(const FTransform& Pose, float SpeedCmPerSec, float ToleranceCm) override
    {
        ++SetTargetCalls;
        if (bRefuse) { return 0; }
        LastPose = Pose;
        LastSpeed = SpeedCmPerSec;
        LastTolerance = ToleranceCm;
        return ++NextSeq;
    }

    virtual FRSMovementState GetMovementState() const override { return State; }

private:
    int64 NextSeq = 0;
};
