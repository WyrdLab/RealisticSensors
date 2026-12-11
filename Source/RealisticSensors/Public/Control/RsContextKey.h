#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "RsContextKey.generated.h"

// NOTE: no tags of the plugin's (no RS_Track, no RS_Name): a key actor never appears in TrackedActors
// `actors[]` nor in the actor-name audits (RS ADR-0047, the render route). It does not tick: the world
// subsystem reads Value at each build.
/**
 * ARsContextKey
 *
 * Holds ONE context key for the world's USensorWorldSubsystem (RS ADR-0047, the render route): its
 * Value, read at every TrackedActors build, is written under `properties.rs.context.<Key>`; "" writes
 * nothing. render_api spawns one per key as a sequence spawnable and keys Value on a string track.
 * The key is claimed in BeginPlay (refused with ONE Error, and not registered, for a bad key or one the
 * store or another actor holds) and given back in EndPlay.
 */
UCLASS()
class REALISTICSENSORS_API ARsContextKey : public AActor
{
    GENERATED_BODY()

public:
    ARsContextKey();

    /** The context key this actor holds: 1-64 characters of [A-Za-z0-9_-]. Read ONCE, at BeginPlay,
     *  where it is claimed (USensorWorldSubsystem::RegisterContextKey): a later change would be ignored
     *  silently, so it is set before play (in the level, or on the spawn node: ExposeOnSpawn) and is not
     *  keyable nor Blueprint-writable (RS ADR-0047, the render route). */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Context", meta = (ExposeOnSpawn = true))
    FString Key;

    /** The key's value, read at every TrackedActors build: "" writes nothing; 1-1024 characters
     *  otherwise (a longer one is not written, with ONE Error). A sequencer string track keys it. */
    UPROPERTY(EditAnywhere, Interp, BlueprintReadWrite, Category = "Realistic Sensors|Context")
    FString Value;

protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
};
