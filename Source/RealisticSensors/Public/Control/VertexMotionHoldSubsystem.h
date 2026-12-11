// VertexMotionHoldSubsystem.h — vertex movement held off on every mesh of a world while a sensor asks for it.
//
// A thermal sensor with Config.bDisableWorldPositionOffset (RS ADR-0055) asks for it: the thermal pass draws a mesh at
// its rest pose (its material has no World Position Offset), so with wind on, every other sensor shows leaves where
// thermal does not, and the true-depth check drops what moved on a mesh it cannot hold still for its own distance
// picture. While the hold lives, every static and skinned mesh component of the world draws without its vertex
// movement, in every view.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "UObject/ObjectKey.h"
#include "VertexMotionHoldSubsystem.generated.h"

class UMeshComponent;

/** Holds vertex movement (World Position Offset) off on every static and skinned mesh component of its world while
 *  at least one holder asks for it, and gives each component it turned off its own setting back when the last holder
 *  leaves (RS ADR-0055).
 *
 *  It turns a component off through the component's own setter (SetEvaluateWorldPositionOffset), so the engine draws
 *  the mesh without its movement in every view: every sensor, the main view, shadows. A component that was already
 *  off is not touched, and is not turned on at the end. A mesh of another kind (not a static or a skinned mesh
 *  component), and a material set to always evaluate its World Position Offset, keep their movement.
 *
 *  It exists in game and play-in-editor worlds only (ShouldCreateSubsystem). */
UCLASS()
class REALISTICSENSORS_API UVertexMotionHoldSubsystem : public UWorldSubsystem
{
    GENERATED_BODY()

public:
    /** NOTE: game and play-in-editor worlds only (UWorld::IsGameWorld), as USensorWorldSubsystem. In an editor world the
     *  switch the hold turns off is a saved property of the placed component: a level saved while it was held would
     *  write it into the user's map. Test: RealisticSensors.VertexMotionHold.GameWorldsOnly.
     *  @param Outer  The world the subsystem would belong to.
     *  @return True for a game or play-in-editor world. */
    virtual bool ShouldCreateSubsystem(UObject* Outer) const override;

    /** Hold the world's vertex movement off for Holder (once per holder; a second call is nothing). The first holder
     *  turns every mesh component off at once (Sweep).
     *  @param Holder  Who asks; held weakly, so one destroyed without Release stops holding at the next sweep. */
    void Acquire(const UObject* Holder);

    /** Holder stops asking. When it was the last holder, every component the hold turned off and that is still off
     *  gets its vertex movement back.
     *  @param Holder  A holder; one that does not hold is nothing. */
    void Release(const UObject* Holder);

    /** @param Holder  Who may hold.
     *  @return True from Holder's Acquire to its Release. */
    bool IsHolder(const UObject* Holder) const;

    /** @return True while any living holder asks (the hold is on). */
    bool IsHeld() const;

    /** @return How many components the hold has turned off and will give back (those that still exist). */
    int32 NumHeldComponents() const;

    /** While held: turn off every registered static and skinned mesh component of the world that has vertex
     *  movement on, the ones made since the last sweep included. Runs at the first Acquire and, while held, before
     *  every render of the world (FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates, which every scene capture and
     *  the end of every frame send), so a component made later (landscape grass is made near a moving camera) is off
     *  before any view draws it. Also drops holders destroyed without a Release, and ends the hold when none is
     *  left.
     *  @return How many components this sweep turned off. */
    int32 Sweep();

    virtual void Deinitialize() override;

private:
    /** FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates, for every world: sweeps when World is this one. */
    void HandlePreSendAllEndOfFrameUpdates(UWorld* InWorld);

    /** Give every held component that is still off its vertex movement back, and stop sweeping. */
    void EndHold();

    /** Who asks for the hold. */
    TArray<TWeakObjectPtr<const UObject>> Holders;

    /** The components this hold turned off, to give back at its end. */
    TArray<TWeakObjectPtr<UMeshComponent>> HeldComponents;

    /** HeldComponents, for the lookup at every sweep. */
    TSet<TObjectKey<UMeshComponent>> HeldKeys;

    /** The pre-render hook, bound while held. */
    FDelegateHandle PreSendHandle;
};
