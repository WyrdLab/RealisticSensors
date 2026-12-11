// Copyright RealisticSensors contributors. SPDX-License-Identifier: Apache-2.0 OR MIT

#include "Sequencer/RSWiredSpawnableBinding.h"

#include "Core/SensorExportUtils.h"   // FSensorExportUtils::GetRsActorName — THE RS_Name rule
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "MovieScene.h"
#include "MovieSceneBindingReferences.h"
#include "MovieSceneSequence.h"
#include "UObject/UnrealType.h"

DEFINE_LOG_CATEGORY_STATIC(LogRSSequencer, Log, All);

namespace
{
	/** RS_Name tag first (exists on every render_api-sequenced actor, editor and game
	 * alike); editor label as a fallback for hand-built sequences.
	 *
	 * Resolved through FSensorExportUtils::GetRsActorName, not an exact FName compare
	 * against "RS_Name:<Name>": the tag is written with ':' but READ with either
	 * separator (ADR-0024), so a hand-authored `RS_Name=Drone` has to wire the same
	 * actor an exact match would have missed. */
	AActor* FindWireTarget(UWorld* World, const FString& Name)
	{
		// Trim the incoming name: it comes off an authored FRSSpawnWiring::TargetActor
		// string, and the RPC filter (find_actors rs_name=) trims its side too — a
		// trailing space in a config must not decide whether a wire resolves.
		const FString Wanted = Name.TrimStartAndEnd();
		// An RS_Name is always a safe folder name (an unsafe one is refused as identity), and
		// render_api stamps a label's SANITIZED form ("Main Camera" -> RS_Name:Main_Camera) — so
		// match the stamped value whether the wire names the label or the stamp.
		const FString WantedKey = FSensorExportUtils::SanitizePathName(Wanted);
		AActor* LabelMatch = nullptr;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			FString RsName;
			if (FSensorExportUtils::GetRsActorName(*It, RsName) && RsName.Equals(WantedKey, ESearchCase::IgnoreCase))
			{
				return *It;
			}
#if WITH_EDITOR
			// Editor-only fallback for an actor render_api did not stamp; the wire may carry the
			// label as authored or sanitized.
			// NOTE: the one label match left (identity by the ADR-0024
			// name everywhere else), kept on purpose: render_api drives the EDITOR (Movie Render
			// Queue via -ExecutePythonScript), so this binding never resolves in a cooked build, and
			// the RS_Name match above wins whenever the actor is stamped.
			if (!LabelMatch && (It->GetActorLabel() == Name || It->GetActorLabel() == Wanted
				|| FSensorExportUtils::SanitizePathName(It->GetActorLabel()) == WantedKey))
			{
				LabelMatch = *It;
			}
#endif
		}
		return LabelMatch;
	}
}

void URSWiredSpawnableBinding::PostSpawnObject(UObject* SpawnedObject, UWorld* WorldContext, const FGuid& BindingId, int32 BindingIndex, UMovieScene& MovieScene, FMovieSceneSequenceIDRef TemplateID, TSharedRef<const UE::MovieScene::FSharedPlaybackState> SharedPlaybackState)
{
	Super::PostSpawnObject(SpawnedObject, WorldContext, BindingId, BindingIndex, MovieScene, TemplateID, SharedPlaybackState);

	AActor* Spawned = Cast<AActor>(SpawnedObject);
	if (!Spawned || !WorldContext)
	{
		return;
	}

	for (const FRSSpawnWiring& Wiring : Wirings)
	{
		AActor* Target = FindWireTarget(WorldContext, Wiring.TargetActor);
		if (!Target)
		{
			UE_LOG(LogRSSequencer, Error, TEXT("WiredSpawnable '%s': wire target '%s' not found in world '%s'"),
				*Spawned->GetName(), *Wiring.TargetActor, *WorldContext->GetName());
			continue;
		}

		FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(Target->GetClass(), *Wiring.TargetProperty);
		if (!Property)
		{
			UE_LOG(LogRSSequencer, Error, TEXT("WiredSpawnable '%s': no object property '%s' on '%s' (%s)"),
				*Spawned->GetName(), *Wiring.TargetProperty, *Wiring.TargetActor, *Target->GetClass()->GetName());
			continue;
		}
		if (!Spawned->GetClass()->IsChildOf(Property->PropertyClass))
		{
			UE_LOG(LogRSSequencer, Error, TEXT("WiredSpawnable '%s' (%s) is not a %s — cannot assign to %s.%s"),
				*Spawned->GetName(), *Spawned->GetClass()->GetName(), *Property->PropertyClass->GetName(),
				*Wiring.TargetActor, *Wiring.TargetProperty);
			continue;
		}

		Property->SetObjectPropertyValue_InContainer(Target, Spawned);
		UE_LOG(LogRSSequencer, Log, TEXT("WiredSpawnable: %s.%s = %s"),
			*Wiring.TargetActor, *Wiring.TargetProperty, *Spawned->GetName());
	}
}

bool URSSequencerBindingHelpers::ConvertToWiredSpawnable(const FMovieSceneBindingProxy& Binding, const TArray<FRSSpawnWiring>& Wirings)
{
	UMovieSceneSequence* Sequence = Binding.Sequence;
	if (!Sequence)
	{
		UE_LOG(LogRSSequencer, Error, TEXT("ConvertToWiredSpawnable: null sequence on binding proxy"));
		return false;
	}

	FMovieSceneBindingReferences* References = Sequence->GetBindingReferences();
	if (!References)
	{
		UE_LOG(LogRSSequencer, Error, TEXT("ConvertToWiredSpawnable: sequence '%s' has no binding references"), *Sequence->GetName());
		return false;
	}

	UMovieSceneSpawnableActorBinding* Existing = Cast<UMovieSceneSpawnableActorBinding>(References->GetCustomBinding(Binding.BindingID, 0));
	if (!Existing)
	{
		UE_LOG(LogRSSequencer, Error, TEXT("ConvertToWiredSpawnable: binding is not a spawnable-actor binding (possessable, or old-style spawnable?)"));
		return false;
	}

	UMovieScene* MovieScene = Sequence->GetMovieScene();
	URSWiredSpawnableBinding* Wired = NewObject<URSWiredSpawnableBinding>(MovieScene, NAME_None, RF_Transactional);
	Wired->SetObjectTemplate(Existing->GetObjectTemplate());
	Wired->SpawnOwnership = Existing->SpawnOwnership;
	Wired->bContinuouslyRespawn = Existing->bContinuouslyRespawn;
	Wired->Wirings = Wirings;

	References->AddOrReplaceBinding(Binding.BindingID, Wired, 0);
	Sequence->MarkPackageDirty();
	UE_LOG(LogRSSequencer, Log, TEXT("ConvertToWiredSpawnable: '%s' binding %s now wires %d target(s)"),
		*Sequence->GetName(), *Binding.BindingID.ToString(), Wirings.Num());
	return true;
}
