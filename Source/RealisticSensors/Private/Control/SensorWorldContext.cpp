// USensorWorldSubsystem's context store (RS ADR-0047): the declared values, who holds each key (the
// store or one ARsContextKey actor), the ONE copy of the rules, what a TrackedActors frame writes, and
// decision 8's Warning when nothing writes them. ExportActorMetadata (SensorWorldTrackedActors.cpp)
// writes them as `properties.rs.context`.

#include "Control/SensorWorldSubsystem.h"
#include "Control/RsContextKey.h"
#include "Core/LogCategories.h"
#include "Core/RsJson.h"   // RS::Json::KeyForMessage — a refused key with a NUL inside it, named as sent
#include "Misc/Paths.h"

namespace
{
    /** Does a frame write an ARsContextKey's Value? The ONE test the write (CollectContext) and decision
     *  8's test (HasContextToWrite) ask (RS ADR-0047): "" writes nothing (decision C; OutWhy left
     *  empty), and a Value that breaks CheckContextValue is not written (OutWhy says why). */
    bool WritesActorValue(const FString& Value, FString& OutWhy)
    {
        OutWhy.Reset();
        return !Value.IsEmpty() && USensorWorldSubsystem::CheckContextValue(Value, OutWhy);
    }
}

// ============================================================================
// The rules (ADR-0047 "Keys and values", A, B, C). render_api's validate_json.py mirrors them.
// ============================================================================

bool USensorWorldSubsystem::CheckContextKey(const FString& Key, FString& OutWhy)
{
    if (Key.IsEmpty())
    {
        OutWhy = FString::Printf(TEXT("a key is 1 to %d characters of [A-Za-z0-9_-]; this one is empty"), MaxContextKeyLength);
        return false;
    }
    if (Key.Len() > MaxContextKeyLength)
    {
        OutWhy = FString::Printf(TEXT("a key is 1 to %d characters of [A-Za-z0-9_-]; this one has %d"), MaxContextKeyLength, Key.Len());
        return false;
    }
    for (const TCHAR C : Key)
    {
        // ASCII ranges, not FChar::IsAlnum: that takes letters of every script.
        const bool bAllowed = (C >= TEXT('A') && C <= TEXT('Z')) || (C >= TEXT('a') && C <= TEXT('z'))
            || (C >= TEXT('0') && C <= TEXT('9')) || C == TEXT('_') || C == TEXT('-');
        if (!bAllowed)
        {
            OutWhy = C == TEXT('.')
                ? FString(TEXT("'.' is not allowed in a key: it would read as nesting"))
                : FString::Printf(TEXT("the character U+%04X is not allowed in a key: only A-Z, a-z, 0-9, '_' and '-'"),
                    static_cast<uint32>(C));
            return false;
        }
    }
    return true;
}

bool USensorWorldSubsystem::CheckContextValue(const FString& Value, FString& OutWhy)
{
    // NOTE: characters are counted as Unicode code points, as Python's len() counts them (render_api's
    // copy of this rule), not as FString::Len's UTF-16 units: a character outside the Basic
    // Multilingual Plane (an emoji) is one character here, as there.
    int32 Characters = 0;
    for (int32 i = 0; i < Value.Len(); ++i)
    {
        const TCHAR C = Value[i];
        const bool bSecondHalfOfPair = C >= 0xDC00 && C <= 0xDFFF && i > 0 && Value[i - 1] >= 0xD800 && Value[i - 1] <= 0xDBFF;
        Characters += bSecondHalfOfPair ? 0 : 1;
    }
    if (Characters == 0)
    {
        OutWhy = FString::Printf(TEXT("a value is 1 to %d characters; this one is empty (an empty value removes the key)"), MaxContextValueLength);
        return false;
    }
    if (Characters > MaxContextValueLength)
    {
        OutWhy = FString::Printf(TEXT("a value is 1 to %d characters; this one has %d"), MaxContextValueLength, Characters);
        return false;
    }
    // NOTE: what the editor cannot carry is refused on every route, as render_api's check_context_value
    // refuses it (one rule, ADR-0047 "Keys and values"): its Python cuts a value at a NUL, and a lone
    // surrogate has no UTF-8 form (a TrackedActors file is UTF-8 without a BOM: FSensorExportUtils::WriteString
    // forces it). UE 5.8's JSON reader keeps both: a "\u0000" escape is a NUL inside the FString, a lone
    // "\ud800" one a lone UTF-16 unit, so the RPC would hand them here.
    // Test: RealisticSensors.Context.Rules.NulAndLoneSurrogate.
    for (int32 i = 0; i < Value.Len(); ++i)
    {
        const TCHAR C = Value[i];
        if (C == 0)
        {
            OutWhy = TEXT("a value may not contain a NUL character (U+0000): render_api's editor Python would cut the value there");
            return false;
        }
        const bool bHigh = C >= 0xD800 && C <= 0xDBFF;
        const bool bLow = C >= 0xDC00 && C <= 0xDFFF;
        if (bHigh && i + 1 < Value.Len() && Value[i + 1] >= 0xDC00 && Value[i + 1] <= 0xDFFF)
        {
            ++i;   // a surrogate pair: one character, with a UTF-8 form
            continue;
        }
        if (bHigh || bLow)
        {
            OutWhy = FString::Printf(TEXT("a value may not contain a lone surrogate (U+D800-U+DFFF; this one has U+%04X at %d): it has no UTF-8 form"),
                static_cast<uint32>(C), i);
            return false;
        }
    }
    return true;
}

bool USensorWorldSubsystem::CheckContextWrite(const FString& Key, const FString& Value, const ARsContextKey* Claimant,
    const TMap<FString, FString>& Store, FString& OutWhy) const
{
    if (!CheckContextKey(Key, OutWhy))
    {
        return false;
    }
    if (!Value.IsEmpty() && !CheckContextValue(Value, OutWhy))
    {
        return false;
    }
    // B: `trial` and `Trial` would be one key to the store and the JSON object, two to a Python reader.
    // A: one owner per key, the first claimant keeps it.
    // NOTE: a lookup, not a scan of the store: TMap<FString, ..>'s default key funcs hash and compare FString
    // ignoring case, so FindId finds the held key in any spelling, and its stored key is the held spelling.
    // A scan per pair made one set_context of N keys cost about N^2/2 compares on the game thread.
    // Test: RealisticSensors.Context.Rules.LargeBatchIsALookup.
    if (const FSetElementId HeldId = Store.FindId(Key); HeldId.IsValidId())
    {
        const FString& HeldKey = Store.Get(HeldId).Key;
        if (!HeldKey.Equals(Key, ESearchCase::CaseSensitive))
        {
            OutWhy = FString::Printf(TEXT("it differs only in case from the held key '%s' (keys that differ only in case are refused)"), *HeldKey);
            return false;
        }
        if (Claimant)
        {
            OutWhy = TEXT("the store holds it (set_context, or Set Context Value); a key has one owner");
            return false;
        }
        // the store's own key: it may change or remove it
    }
    for (const FContextKeyHolder& Holder : ContextKeyHolders)
    {
        const ARsContextKey* Actor = Holder.Actor.Get();
        if (!Actor || Actor == Claimant || !Holder.Key.Equals(Key, ESearchCase::IgnoreCase))
        {
            continue;
        }
        OutWhy = Holder.Key.Equals(Key, ESearchCase::CaseSensitive)
            ? FString::Printf(TEXT("the ARsContextKey actor '%s' holds it; a key has one owner"), *Actor->GetName())
            : FString::Printf(TEXT("it differs only in case from the key '%s' the ARsContextKey actor '%s' holds (keys that differ only in case are refused)"),
                *Holder.Key, *Actor->GetName());
        return false;
    }
    return true;
}

// ============================================================================
// The store
// ============================================================================

bool USensorWorldSubsystem::SetContextValues(const TArray<TPair<FString, FString>>& Values, bool bClearFirst,
    TArray<FString>& OutRefusals)
{
    // All or nothing: the pairs are applied to a copy, which replaces the store only when none was refused.
    TMap<FString, FString> Next;
    if (!bClearFirst)
    {
        Next = ContextValues;
    }
    bool bRefused = false;
    for (const TPair<FString, FString>& Pair : Values)
    {
        FString Why;
        if (!CheckContextWrite(Pair.Key, Pair.Value, /*Claimant: the store*/ nullptr, Next, Why))
        {
            OutRefusals.Add(FString::Printf(TEXT("'%s': %s"), *RS::Json::KeyForMessage(Pair.Key), *Why));
            bRefused = true;
            continue;
        }
        if (Pair.Value.IsEmpty())
        {
            Next.Remove(Pair.Key);   // C: "" is "not set"
        }
        else
        {
            Next.Add(Pair.Key, Pair.Value);
        }
    }
    if (bRefused)
    {
        return false;
    }
    ContextValues = MoveTemp(Next);
    WarnContextNotWritten();
    return true;
}

bool USensorWorldSubsystem::SetContextValue(const FString& Key, const FString& Value)
{
    TArray<FString> Refusals;
    if (SetContextValues({ TPair<FString, FString>(Key, Value) }, /*bClearFirst*/ false, Refusals))
    {
        return true;
    }
    UE_LOG(LogRealisticSensors, Error, TEXT("SensorWorldSubsystem: Set Context Value refused - %s; nothing changed (RS ADR-0047)"),
        *FString::Join(Refusals, TEXT("; ")));
    return false;
}

bool USensorWorldSubsystem::RemoveContextValue(const FString& Key)
{
    TArray<FString> Refusals;
    if (SetContextValues({ TPair<FString, FString>(Key, FString()) }, /*bClearFirst*/ false, Refusals))
    {
        return true;
    }
    UE_LOG(LogRealisticSensors, Error, TEXT("SensorWorldSubsystem: Remove Context Value refused - %s; nothing changed (RS ADR-0047)"),
        *FString::Join(Refusals, TEXT("; ")));
    return false;
}

void USensorWorldSubsystem::ClearContext()
{
    ContextValues.Empty();   // A: the actors' keys stay
}

TMap<FString, FString> USensorWorldSubsystem::GetContext() const
{
    TArray<FRsContextEntry> Entries;
    CollectContext(Entries, /*bEveryHeldKey*/ false);
    TMap<FString, FString> Out;
    for (const FRsContextEntry& Entry : Entries)
    {
        Out.Add(Entry.Key, Entry.Value);
    }
    return Out;
}

TArray<FRsContextEntry> USensorWorldSubsystem::GetContextEntries() const
{
    // Decision A: get_context "returns every key with its owner" — an actor's key with no value to
    // write too (Value ""), so a caller refused a key that is not in a frame is shown who holds it.
    TArray<FRsContextEntry> Entries;
    CollectContext(Entries, /*bEveryHeldKey*/ true);
    return Entries;
}

void USensorWorldSubsystem::CollectContext(TArray<FRsContextEntry>& Out, bool bEveryHeldKey) const
{
    Out.Reset();
    for (const TPair<FString, FString>& Pair : ContextValues)
    {
        Out.Add({ Pair.Key, Pair.Value, ContextStoreOwner });
    }
    for (const FContextKeyHolder& Holder : ContextKeyHolders)
    {
        const ARsContextKey* Actor = Holder.Actor.Get();
        if (!IsValid(Actor))
        {
            continue;
        }
        FString Why;
        if (!WritesActorValue(Actor->Value, Why))
        {
            // C: "" writes nothing. A bad Value is not written either, said once per actor.
            if (!Why.IsEmpty() && !ContextBadValueSaid.Contains(Actor))
            {
                ContextBadValueSaid.Add(Actor);
                UE_LOG(LogRealisticSensors, Error,
                    TEXT("SensorWorldSubsystem: the ARsContextKey actor '%s' holds the key '%s' with a value that is not written - %s "
                         "(said once per actor; RS ADR-0047)"), *Actor->GetName(), *Holder.Key, *Why);
            }
            if (bEveryHeldKey)
            {
                Out.Add({ Holder.Key, FString(), Actor->GetName() });   // held, nothing to write
            }
            continue;
        }
        Out.Add({ Holder.Key, Actor->Value, Actor->GetName() });
    }
    // Case-sensitive ordinal order (UTF-16 units): for keys of [A-Za-z0-9_-] it is Python's sorted().
    Out.Sort([](const FRsContextEntry& A, const FRsContextEntry& B) { return FCString::Strcmp(*A.Key, *B.Key) < 0; });
}

// ============================================================================
// The key actors (the render route)
// ============================================================================

bool USensorWorldSubsystem::RegisterContextKey(ARsContextKey* KeyActor)
{
    if (!KeyActor)
    {
        return false;
    }
    ContextKeyHolders.RemoveAll([](const FContextKeyHolder& Holder) { return !Holder.Actor.IsValid(); });
    if (ContextKeyHolders.ContainsByPredicate([KeyActor](const FContextKeyHolder& Holder) { return Holder.Actor.Get() == KeyActor; }))
    {
        return true;
    }
    FString Why;
    if (!CheckContextWrite(KeyActor->Key, /*Value: read at each build*/ FString(), KeyActor, ContextValues, Why))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SensorWorldSubsystem: the ARsContextKey actor '%s' is refused the key '%s' - %s; it is not registered, "
                 "and its Value is never written (RS ADR-0047)"), *KeyActor->GetName(), *KeyActor->Key, *Why);
        return false;
    }
    ContextKeyHolders.Add({ KeyActor, KeyActor->Key });
    WarnContextNotWritten();
    UE_LOG(LogRealisticSensors, Log, TEXT("SensorWorldSubsystem: the ARsContextKey actor '%s' holds the context key '%s'"),
        *KeyActor->GetName(), *KeyActor->Key);
    return true;
}

void USensorWorldSubsystem::UnregisterContextKey(ARsContextKey* KeyActor)
{
    ContextKeyHolders.RemoveAll([KeyActor](const FContextKeyHolder& Holder)
    {
        return !Holder.Actor.IsValid() || Holder.Actor.Get() == KeyActor;
    });
    ContextBadValueSaid.Remove(KeyActor);
}

// ============================================================================
// Decision 8: no silent loss
// ============================================================================

bool USensorWorldSubsystem::HasContextToWrite() const
{
    if (!ContextValues.IsEmpty())
    {
        return true;
    }
    // The write's own test (WritesActorValue), so decision 8 never warns of values no frame would write.
    return ContextKeyHolders.ContainsByPredicate([](const FContextKeyHolder& Holder)
    {
        const ARsContextKey* Actor = Holder.Actor.Get();
        FString Why;
        return IsValid(Actor) && WritesActorValue(Actor->Value, Why);
    });
}

void USensorWorldSubsystem::WarnContextNotWritten()
{
    if (bContextNotWrittenSaid || !Driver.IsSessionActive() || bExportActorMetadata || !HasContextToWrite())
    {
        return;
    }
    bContextNotWrittenSaid = true;
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("SensorWorldSubsystem: context values are held, but session '%s' writes no TrackedActors (bExportActorMetadata is off), "
             "so its frames carry none of them (RS ADR-0047 decision 8; said once per session)"),
        *FPaths::GetCleanFilename(Driver.GetSessionRoot()));
}

void USensorWorldSubsystem::NoteControllerCapture(uint64 SessionKey, const FString& OwnerLogName)
{
    // Silent only once the world session's TrackedActors has carried them: a session that writes the
    // file but has built no frame yet (Manual with no capture, a long FixedTimestep) has carried nothing.
    if (Driver.IsSessionActive() && bExportActorMetadata && bTrackedActorsFrameBuilt)
    {
        return;
    }
    if (SessionKey == 0 || ContextNotWrittenControllerSessions.Contains(SessionKey) || !HasContextToWrite())
    {
        return;
    }
    ContextNotWrittenControllerSessions.Add(SessionKey);
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("SensorWorldSubsystem: context values are held, but %s records while no world session has written a TrackedActors "
             "frame (a controller session writes none), so its frames carry none of them (RS ADR-0047 decision 8; said once per "
             "controller session)"), *OwnerLogName);
}
