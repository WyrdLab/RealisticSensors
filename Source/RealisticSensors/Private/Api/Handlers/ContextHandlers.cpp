// ContextHandlers.cpp
//
// The context methods (RS ADR-0047, "The control API, live"): set_context and get_context, over the
// world's context store (USensorWorldSubsystem, Control/SensorWorldContext.cpp), which holds the rules.
// RsApiHandlers::RegisterAll (Api/SensorApiHandlers.cpp) registers them.

#include "Api/Handlers/RsApiHandlers.h"

#include "Api/SensorApiReasons.h"   // RsReason — every error.data.reason this file sends

#include "Control/SensorWorldSubsystem.h"
#include "Core/RsJson.h"   // RS::Json::KeyString, KeyForMessage — a key with a NUL inside it, kept whole
#include "Engine/World.h"

namespace RsApiHandlers
{
namespace
{
    /** The world's context store, or the -32603 a context method answers without one. */
    USensorWorldSubsystem* ContextStoreOf(USensorApiSubsystem* Sub, FRsRpcError& OutError)
    {
        UWorld* World = WorldOf(Sub);
        if (!World) { OutError = Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); return nullptr; }
        USensorWorldSubsystem* WS = World->GetSubsystem<USensorWorldSubsystem>();
        if (!WS) { OutError = Fail(RsErr_InternalError, TEXT("USensorWorldSubsystem unavailable"), RsReason::SubsystemUnavailable); }
        return WS;
    }

    /** Both methods' reply: every HELD key with its value and owner (ADR-0047 decision A), as
     *  USensorWorldSubsystem::GetContextEntries lists them — sorted by key, case-sensitive ordinal (a
     *  list, so the order is part of the reply), an actor's key with no value to write as value "". */
    TSharedPtr<FJsonObject> ContextEntriesJson(const USensorWorldSubsystem& WS)
    {
        TArray<TSharedPtr<FJsonValue>> Entries;
        for (const FRsContextEntry& Entry : WS.GetContextEntries())
        {
            TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
            Obj->SetStringField(TEXT("key"), Entry.Key);
            Obj->SetStringField(TEXT("value"), Entry.Value);
            Obj->SetStringField(TEXT("owner"), Entry.Owner);
            Entries.Add(MakeShared<FJsonValueObject>(Obj));
        }
        TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
        Result->SetArrayField(TEXT("entries"), Entries);
        return Result;
    }

    /** A JSON value's type in a refusal's words. */
    const TCHAR* ContextValueTypeName(EJson Type)
    {
        switch (Type)
        {
        case EJson::Number:  return TEXT("a number");
        case EJson::Boolean: return TEXT("a boolean");
        case EJson::Array:   return TEXT("an array");
        case EJson::Object:  return TEXT("an object");
        default:             return TEXT("not a string");
        }
    }
}

    // ---- set_context ----
    // Merge `values` into the store, all or nothing (USensorWorldSubsystem::SetContextValues): null or ""
    // removes a key (decision C), `clear` first empties the STORE's keys, never an actor's (decision A).
    // The schema says only that `values` is an object: the checker has no pattern, maxLength or
    // propertyNames (ADR-0044 decision 4), so this handler judges each pair (ADR-0044 decision 1): its
    // value's type here, its key and value by the store's rules. Every refused pair is one line of the
    // -32602 context_refused, data.refusals; nothing changed.
    // NOTE: FJsonObject's keys ignore case (ADR-0044 decision 6), so two spellings of one key in ONE call
    // ({"trial": .., "Trial": ..}) reach this handler as one key, the last spelling with the last value
    // (UE 5.8's reader; test Context.Rpc.SetMergeRemove), and cannot be refused here; rs_client's
    // set_context refuses them before sending. A case twin of a HELD key is refused (decision B).
    // Test: RealisticSensors.Context.Rpc.*.
    USensorApiSubsystem::FRpcHandler MakeSetContext(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            USensorWorldSubsystem* WS = ContextStoreOf(Sub, Error);
            if (!WS) { return Error; }

            const TSharedPtr<FJsonObject>& Values = Params->GetObjectField(TEXT("values"));   // required (the params schema)
            bool bClear = false;
            Params->TryGetBoolField(TEXT("clear"), bClear);

            TArray<TPair<FString, FString>> Pairs;
            TArray<FString> Refusals;
            for (const auto& KV : Values->Values)
            {
                // At its full length: a key holding a NUL is refused by the key rule, never cut to the name
                // before the NUL (RS::Json::KeyString; test Context.Rpc.Refusals).
                const FString Key = RS::Json::KeyString(KV.Key);
                const TSharedPtr<FJsonValue>& Value = KV.Value;
                if (!Value.IsValid() || Value->IsNull())
                {
                    Pairs.Emplace(Key, FString());   // null removes the key, as "" does (decision C)
                }
                else if (Value->Type == EJson::String)
                {
                    Pairs.Emplace(Key, Value->AsString());
                }
                else
                {
                    // Decision 4: strings in a flat map; numbers, booleans and nesting are refused.
                    Refusals.Add(FString::Printf(TEXT("'%s': a value is a string, or null to remove the key; this one is %s"),
                        *RS::Json::KeyForMessage(Key), ContextValueTypeName(Value->Type)));
                }
            }
            // A value of the wrong type is refused before the store judges the rest: the call changes nothing
            // either way, and the store has no dry run.
            if (Refusals.IsEmpty())
            {
                WS->SetContextValues(Pairs, bClear, Refusals);
            }
            if (!Refusals.IsEmpty())
            {
                FRsRpcError Refused = Fail(RsErr_InvalidParams,
                    FString::Printf(TEXT("set_context refused - %s; nothing changed (RS ADR-0047)"), *FString::Join(Refusals, TEXT("; "))),
                    RsReason::ContextRefused, TEXT("values"));
                TArray<TSharedPtr<FJsonValue>> Lines;
                for (const FString& Line : Refusals) { Lines.Add(MakeShared<FJsonValueString>(Line)); }
                Refused.Data->SetArrayField(TEXT("refusals"), Lines);
                return Refused;
            }
            return ContextEntriesJson(*WS);
        };
    }

    // ---- get_context ----
    // Every held key with its value and owner, sorted by key (ADR-0047 decision A). Test:
    // RealisticSensors.Context.Rpc.ClearKeepsActorKeys.
    USensorApiSubsystem::FRpcHandler MakeGetContext(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& /*Params*/)
            -> FRsRpcReply
        {
            FRsRpcError Error;
            USensorWorldSubsystem* WS = ContextStoreOf(Sub, Error);
            if (!WS) { return Error; }
            return ContextEntriesJson(*WS);
        };
    }
}
