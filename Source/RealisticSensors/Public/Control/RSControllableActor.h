#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "RSControllableActor.generated.h"

/**
 * FRSMovementState
 *
 * A snapshot of an IRSControllableActor's progress toward its current target, as
 * `get_movement_state` reports it.
 */
USTRUCT()
struct FRSMovementState
{
    GENERATED_BODY()

    /** False until the first SetTarget, and again once the implementation CANCELS its target (the thermal
     *  host project's mover: an external teleport). Target is meaningless while false. */
    UPROPERTY()
    bool bHasTarget = false;

    /** The target numbered TargetSeq has been reached. Stays true until a new SetTarget. */
    UPROPERTY()
    bool bReached = false;

    /** The latest target's sequence number (0 = none yet). With bHasTarget false after a cancel it
     *  still names the cancelled target, so a waiter can tell "cancelled" from "not yet reached". */
    UPROPERTY()
    int64 TargetSeq = 0;

    /** World pose now. */
    UPROPERTY()
    FTransform Current;

    /** World pose commanded by TargetSeq. */
    UPROPERTY()
    FTransform Target;

    /** World-frame linear velocity, cm/s (zero once reached). */
    UPROPERTY()
    FVector VelocityCmPerSec = FVector::ZeroVector;
};

UINTERFACE(MinimalAPI, meta = (CannotImplementInterfaceInBlueprint))
class URSControllableActor : public UInterface
{
    GENERATED_BODY()
};

/**
 * IRSControllableActor
 *
 * The thin contract through which RS forwards an externally commanded target pose to an actor
 * (RPCs `set_actor_target` / `get_movement_state`). RS dispatches to it and knows nothing of how
 * the actor gets there: the mover itself lives in the consuming project, which implements this
 * interface on its own actor class.
 *
 * NOTE: this contract exists for the STANDALONE path (RS's own RPC server, no Tempo). Under a host
 * that owns world control (Tempo's movement services) it is redundant: the host commands the
 * actor and RS only observes it. It must not grow (RS ADR-0037): keep it at these two calls. If it
 * gains throttle, gear or gimbal, RS has quietly become a vehicle API. Teleport stays
 * `set_actor_transform`.
 */
class REALISTICSENSORS_API IRSControllableActor
{
    GENERATED_BODY()

public:
    /**
     * Command the actor toward Pose (world; scale ignored) at SpeedCmPerSec, arriving when within
     * ToleranceCm. Supersedes any previous target. Returns the new target's sequence number, >= 1
     * and strictly increasing per actor; 0 means the target was refused (a non-finite pose, one
     * outside the large-world bounds, a speed that is not > 0, a negative tolerance) and the previous
     * target stands. An implementation may later CANCEL a target (see FRSMovementState::bHasTarget).
     * @param Pose           The target world pose; its scale is ignored.
     * @param SpeedCmPerSec  The speed to move at, cm/s; must be > 0.
     * @param ToleranceCm    The arrival distance, cm; must be >= 0.
     * @return The new target's sequence number (>= 1); 0 when refused.
     */
    virtual int64 SetTarget(const FTransform& Pose, float SpeedCmPerSec, float ToleranceCm) = 0;

    /** The actor's progress toward its current target, as `get_movement_state` reports it.
     *  @return The snapshot (FRSMovementState). */
    virtual FRSMovementState GetMovementState() const = 0;
};
