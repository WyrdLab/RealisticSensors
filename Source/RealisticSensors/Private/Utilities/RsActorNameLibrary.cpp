#include "Utilities/RsActorNameLibrary.h"
#include "Utilities/RsActorNames.h"
#include "Core/RsNameLedger.h"
#include "Engine/Engine.h"
#include "Engine/World.h"

namespace
{
	/** The world an audit is asked about: null (and a refused audit) when the context has none. */
	UWorld* WorldOf(const UObject* WorldContextObject)
	{
		return GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	}
}

void URsActorNameLibrary::SetRsName(AActor* Actor, const FString& Name, bool& bSuccess, FString& AssignedName, FString& Error, bool bMakeUnique)
{
	// NOTE: void with the outputs as OUTPUTS, not `bool` plus the rest: the engine's Python binding
	// packs a bool return with one output as None on false and the bare output on true, so a
	// script would lose the reason and read success as falsy. Three outputs are a
	// (success, assigned_name, error) tuple there and three pins in Blueprint.
	// NOTE: bMakeUnique is LAST, after the outputs, so that it can carry a default: Python then
	// takes `set_rs_name(actor, name)` as well as `set_rs_name(actor, name, make_unique=True)`.
	// The Blueprint node shows it with the inputs all the same.
	bSuccess = FRsActorNames::SetRsName(Actor, Name, bMakeUnique, AssignedName, Error);
}

FString URsActorNameLibrary::GetRsName(const AActor* Actor, bool& bHasRsName)
{
	return FRsActorNames::GetRsName(Actor, bHasRsName);
}

int32 URsActorNameLibrary::GetWorldsStarted()
{
	return FRsNameReports::GetWorldsStarted();
}

int32 URsActorNameLibrary::GetWorldsEnded()
{
	return FRsNameReports::GetWorldsEnded();
}

FString URsActorNameLibrary::GetEndedWorldActorNames(int32 Since)
{
	return FRsNameReports::EndedSince(Since);
}

FString URsActorNameLibrary::AuditActorNames(const UObject* WorldContextObject, const FString& Scope, bool bRestamp)
{
	return FRsActorNames::AuditWorld(WorldOf(WorldContextObject), Scope, bRestamp).ToJson();
}

FString URsActorNameLibrary::TagActorNames(const UObject* WorldContextObject, const FString& Scope, bool bRestamp)
{
	return FRsActorNames::TagWorld(WorldOf(WorldContextObject), Scope, bRestamp).ToJson();
}

FString URsActorNameLibrary::UnmarkLevel(const UObject* WorldContextObject)
{
	return FRsActorNames::UnmarkWorld(WorldOf(WorldContextObject)).ToJson();
}
