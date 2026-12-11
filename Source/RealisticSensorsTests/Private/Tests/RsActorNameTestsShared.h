// The helpers two or more of the actor-name test files (RsActorName*Tests.cpp) use, as they were in the one
// file; each of those files includes this header last. Purpose: RsActorNameTests.cpp.
#pragma once

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"
#include "../TestSensor.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/RsNameRegistry.h"
#include "Core/SensorCoreTypes.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "Utilities/RsActorNameLibrary.h"
#include "Utilities/RsActorNames.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    using namespace RsNameTestHelpers;

    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The text every SetRsName refusal carries. */
    const TCHAR* const SetRefusedText = TEXT("SetRsName: REFUSED");
    /** The text of the name ledger's clash Error (FRsNameLedger::Note). */
    const TCHAR* const SharedNameText = ClashText;
    /** The one mark, as it is written. */
    const TCHAR* const TheMark = TEXT("RS_ActorNames=exported");
    /** A name that ends with whitespace SanitizePathName leaves alone and the tag reader trims
     *  (EM SPACE). The tests that use it check both halves of that first. */
    const TCHAR* const NameEndingInWhitespace = TEXT("Gate ");

    const FRsActorNameRow* RowOf(const FRsActorNameAudit& Audit, const AActor* Actor)
    {
        return Audit.Rows.FindByPredicate([Actor](const FRsActorNameRow& Row) { return Row.Actor.Get() == Actor; });
    }

    /** A row's problems as "untagged,shared"; "<no row>" for an actor that is not in scope. */
    FString ProblemsOf(const FRsActorNameAudit& Audit, const AActor* Actor)
    {
        const FRsActorNameRow* Row = RowOf(Audit, Actor);
        if (!Row) { return TEXT("<no row>"); }
        TArray<FString> P;
        if (Row->bUntagged) { P.Add(TEXT("untagged")); }
        if (Row->bRefused)  { P.Add(TEXT("refused")); }
        if (Row->bMulti)    { P.Add(TEXT("multi")); }
        if (Row->bShared)   { P.Add(TEXT("shared")); }
        if (Row->bStale)    { P.Add(TEXT("stale")); }
        return FString::Join(P, TEXT(","));
    }

    /** A row's plan as "stamp:<value>", "blocked" or "none"; "<no row>" out of scope. */
    FString PlanOf(const FRsActorNameAudit& Audit, const AActor* Actor)
    {
        const FRsActorNameRow* Row = RowOf(Audit, Actor);
        if (!Row) { return TEXT("<no row>"); }
        switch (Row->Plan)
        {
        case ERsActorNamePlan::Stamp:   return FString::Printf(TEXT("stamp:%s"), *Row->StampValue);
        case ERsActorNamePlan::Blocked: return TEXT("blocked");
        default:                        return TEXT("none");
        }
    }

    /** An actor's tags as "A|B|C", in order. */
    FString TagsOf(const AActor* Actor)
    {
        TArray<FString> Tags;
        for (const FName& Tag : Actor->Tags) { Tags.Add(Tag.ToString()); }
        return FString::Join(Tags, TEXT("|"));
    }

    /** The RS_ tags a world's WorldSettings carries, as "A|B" (the mark, and anything like it). */
    FString MarkTagsOf(const UWorld* World)
    {
        TArray<FString> Tags;
        for (const FName& Tag : World->GetWorldSettings()->Tags)
        {
            if (Tag.ToString().StartsWith(TEXT("RS_"))) { Tags.Add(Tag.ToString()); }
        }
        return FString::Join(Tags, TEXT("|"));
    }

    /** A report's `warnings.shared_with_unwritten` entry for the written Name and the written Actor;
     *  null when there is none. */
    TSharedPtr<FJsonObject> UnwrittenSharersOf(const TSharedPtr<FJsonObject>& Report, const TCHAR* Name, const AActor* Written)
    {
        const TSharedPtr<FJsonObject>* Warnings = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
        if (!Report.IsValid() || !Report->TryGetObjectField(TEXT("warnings"), Warnings)
            || !(*Warnings)->TryGetArrayField(TEXT("shared_with_unwritten"), List)) { return nullptr; }
        for (const TSharedPtr<FJsonValue>& V : *List)
        {
            const TSharedPtr<FJsonObject> E = V->AsObject();
            FString EName, EActor;
            if (E.IsValid() && E->TryGetStringField(TEXT("name"), EName) && EName.Equals(Name, ESearchCase::IgnoreCase)
                && E->TryGetStringField(TEXT("actor"), EActor) && EActor == Written->GetPathName())
            {
                return E;
            }
        }
        return nullptr;
    }

    /** An entry's `others` paths; empty for null. */
    TArray<FString> OthersOf(const TSharedPtr<FJsonObject>& Entry)
    {
        TArray<FString> Out;
        const TArray<TSharedPtr<FJsonValue>>* Others = nullptr;
        if (Entry.IsValid() && Entry->TryGetArrayField(TEXT("others"), Others))
        {
            for (const TSharedPtr<FJsonValue>& V : *Others) { Out.Add(V->AsString()); }
        }
        return Out;
    }

    /** An int field of a report (or entry); -1 when it has none. */
    int32 CountOf(const TSharedPtr<FJsonObject>& O, const TCHAR* Field)
    {
        int32 Value = -1;
        return O.IsValid() && O->TryGetNumberField(Field, Value) ? Value : -1;
    }

    /** The `actor_names` of a recording reply, or null. */
    TSharedPtr<FJsonObject> ActorNamesOf(const TSharedPtr<FJsonObject>& Reply)
    {
        const TSharedPtr<FJsonObject>* Report = nullptr;
        return Reply.IsValid() && Reply->TryGetObjectField(TEXT("actor_names"), Report) ? *Report : nullptr;
    }

    /** A write as the running world session's TrackedActors makes one. */
    FString WriteAsTracked(USensorWorldSubsystem* WS, const AActor* Actor)
    {
        return FRsNameRegistry::NameForWriting(Actor, FRsNameRegistry::WriteBy(ERsNameWriter::TrackedActor, WS->GetCaptureDriver(), *WS));
    }

    /** Created at runtime, in the audit's `exported` scope by its tags and components, and not
     *  named by one usable RS_Name tag: what a marked level's session-start Warning calls
     *  `created at runtime`, asked of one actor. NOTE: the scope is the AUDIT's. The session's
     *  report does not ask it — it reports what the outputs wrote (Names.Report.WrittenActorIsUnnamedWhateverItsTagsSay). */
    bool IsUnnamedSpawnedExport(const AActor* Actor)
    {
        const FRsActorNameStanding Standing = FRsActorNames::JudgeActor(Actor);
        return Standing.bSpawned && Standing.IsUnnamed() && FRsNameRegistry::MightAnyWrite(Actor, FRsWorldSensors());
    }

    /** An RPC as the server dispatches it, without HTTP; its result, or null when it failed. */
    TSharedPtr<FJsonObject> InvokeRpc(USensorApiSubsystem* Api, const TCHAR* Method, const TSharedPtr<FJsonObject>& Params = nullptr)
    {
        int32 Code = 0;
        FString Msg;
        return Api->InvokeMethod(Method, Params.IsValid() ? Params : MakeShared<FJsonObject>(), Code, Msg);
    }

    /** Set RS Name as Blueprint and Python call it, Make Unique off. */
    bool SetName(AActor* Actor, const TCHAR* Name, FString& OutError)
    {
        bool bSuccess = false;
        FString Assigned;
        URsActorNameLibrary::SetRsName(Actor, Name, bSuccess, Assigned, OutError);
        return bSuccess;
    }

    /** What one Set RS Name call handed back. */
    struct FSetResult
    {
        bool bSuccess = false;
        FString Assigned;
        FString Error;
    };

    /** Set RS Name with every pin, as Blueprint and Python call it. The outputs start as
     *  something a call must overwrite. */
    FSetResult SetNameFull(AActor* Actor, const TCHAR* Name, bool bMakeUnique)
    {
        FSetResult R;
        R.Assigned = TEXT("<untouched>");
        R.Error = TEXT("<untouched>");
        URsActorNameLibrary::SetRsName(Actor, Name, R.bSuccess, R.Assigned, R.Error, bMakeUnique);
        return R;
    }

    UTestSensor* AddTestSensor(AActor* Host, const TCHAR* Name, ESensorControlMode Mode)
    {
        UTestSensor* S = NewObject<UTestSensor>(Host, FName(Name));
        S->GetCommonSettings().ControlMode = Mode;
        S->GetCommonSettings().bExportConfigMetadata = false;
        Host->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    }
}

#endif // WITH_DEV_AUTOMATION_TESTS
