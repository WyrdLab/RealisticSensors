// Copyright RealisticSensors contributors. SPDX-License-Identifier: Apache-2.0 OR MIT

#pragma once

#include "CoreMinimal.h"
#include "Bindings/MovieSceneSpawnableActorBinding.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "MovieSceneBindingProxy.h"
#include "RSWiredSpawnableBinding.generated.h"

/** One "wire": after this binding spawns its actor, point TargetActor.TargetProperty at it. */
USTRUCT(BlueprintType)
struct FRSSpawnWiring
{
	GENERATED_BODY()

	/** The PLACED actor to wire into: matched against the actor's RS_Name tag VALUE first
	 * (render_api tags every sequenced actor), then, in the editor only, by actor label as a
	 * fallback. Resolved through FSensorExportUtils::GetRsActorName, so the tag may be written
	 * with EITHER separator — `RS_Name:Drone` and `RS_Name=Drone` both answer to "Drone"
	 * (ADR-0024). Compared trimmed, in its sanitized form ("Main Camera" matches Main_Camera),
	 * and case-insensitively. Not found: an Error, and this wire is skipped. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Wiring")
	FString TargetActor;

	/** An OBJECT-REFERENCE UPROPERTY on the target (e.g. BP_SplinePath's "ActorToMove"), by
	 *  name, ignoring case. No such property, or one whose class the spawned actor is not: an
	 *  Error, and this wire is skipped. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Wiring")
	FString TargetProperty;
};

// WHY THIS CLASS EXISTS. Sequencer object-property tracks store soft object PATHS
// (FMovieSceneObjectPathChannel -> TSoftObjectPtr), and a spawnable has no path until
// it exists — so no config value, property track, or build-time reference can ever
// point an object property (BP_SplinePath.ActorToMove) at a spawnable. PostSpawnObject
// is the engine-sanctioned hook for exactly this ("custom post-spawn setup",
// MovieSceneSpawnableBinding.h). Decided with the owner 2026-07-10 over the
// alternative (a Blueprint event on every spawnable class) because it is generic:
// any spawned actor — including bare SkeletalMeshActors with no Blueprint — can be
// wired into any actor relationship, declared from JSON (render_api spawn.wire_to).
/**
 * A spawnable-actor binding that wires the spawned actor into other actors' object
 * properties the instant it spawns (Wirings, applied at every spawn). render_api installs it
 * through URSSequencerBindingHelpers::ConvertToWiredSpawnable.
 */
UCLASS(BlueprintType, EditInlineNew, DefaultToInstanced, Meta = (DisplayName = "Wired Spawnable Actor"))
class REALISTICSENSORS_API URSWiredSpawnableBinding : public UMovieSceneSpawnableActorBinding
{
	GENERATED_BODY()

public:
	/** Applied in order at every (re)spawn of this binding's actor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Wiring")
	TArray<FRSSpawnWiring> Wirings;

protected:
	virtual void PostSpawnObject(UObject* SpawnedObject, UWorld* WorldContext, const FGuid& BindingId, int32 BindingIndex, UMovieScene& MovieScene, FMovieSceneSequenceIDRef TemplateID, TSharedRef<const UE::MovieScene::FSharedPlaybackState> SharedPlaybackState) override;
};

/** Editor-scripting surface: render_api calls this to install the wired binding. */
UCLASS()
class REALISTICSENSORS_API URSSequencerBindingHelpers : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Replace a spawnable's custom binding (UMovieSceneSpawnableActorBinding, which is
	 * what CreateSpawnable produces in 5.7) with a URSWiredSpawnableBinding carrying
	 * the given wirings. The actor template and spawn settings carry over; tracks on
	 * the binding are untouched. Returns false, with an error log naming the reason,
	 * on any failure — callers under strict_variables should abort on false.
	 * @param Binding  The sequence binding to convert; it must be a spawnable-actor binding.
	 * @param Wirings  The wirings the new binding applies, in order, at every spawn.
	 * @return true once the binding is replaced; false when the proxy has no sequence, the
	 *         sequence has no binding references, or the binding is not a spawnable actor.
	 */
	UFUNCTION(BlueprintCallable, Category = "RealisticSensors|Sequencer")
	static bool ConvertToWiredSpawnable(const FMovieSceneBindingProxy& Binding, const TArray<FRSSpawnWiring>& Wirings);
};
