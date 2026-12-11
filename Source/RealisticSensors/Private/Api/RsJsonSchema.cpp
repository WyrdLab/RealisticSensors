// RsJsonSchema.cpp
#include "Api/RsJsonSchema.h"

#include "Api/SensorApiReasons.h"
#include "Core/RsJson.h"   // RS::Json::KeyString, KeyForMessage — every key at its full length

#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace
{
    /** Deeper than any params the schema describes; stops a $ref cycle from recursing for ever. */
    constexpr int32 MaxDepth = 64;

    /** Keys a schema node may carry that check nothing: annotations, and RS's "x-" extensions. */
    bool IsIgnoredKey(const FString& Key)
    {
        return Key == TEXT("description") || Key == TEXT("default") || Key == TEXT("examples") || Key == TEXT("title")
            || Key.StartsWith(TEXT("x-"), ESearchCase::CaseSensitive);
    }

    bool IsNonNegativeInteger(const TSharedPtr<FJsonValue>& V)
    {
        if (!V.IsValid() || V->Type != EJson::Number) { return false; }
        const double D = V->AsNumber();
        return FMath::IsFinite(D) && D >= 0.0 && D == FMath::FloorToDouble(D);
    }

    /** Check one schema node's keywords, recursively: every keyword the checker implements, in a
     *  shape it implements, else false with OutError naming the keyword and its path. */
    bool AuditNode(const TSharedPtr<FJsonObject>& Node, const FString& Path,
                   const TFunctionRef<bool(const FString&)>& RefResolves, FString& OutError)
    {
        for (const auto& KV : Node->Values)
        {
            const FString Key = RS::Json::KeyString(KV.Key);
            const TSharedPtr<FJsonValue>& V = KV.Value;
            const FString At = Path + TEXT("/") + Key;
            if (IsIgnoredKey(Key)) { continue; }
            if (Key == TEXT("type"))
            {
                static const TSet<FString> Types = { TEXT("object"), TEXT("array"), TEXT("string"), TEXT("number"),
                                                     TEXT("integer"), TEXT("boolean"), TEXT("null") };
                FString T;
                if (V->Type != EJson::String || !V->TryGetString(T) || !Types.Contains(T))
                {
                    OutError = FString::Printf(TEXT("%s: 'type' must be one type name (a type list is not implemented)"), *At);
                    return false;
                }
            }
            else if (Key == TEXT("properties"))
            {
                if (V->Type != EJson::Object) { OutError = At + TEXT(": 'properties' must be an object"); return false; }
                for (const auto& Prop : V->AsObject()->Values)
                {
                    if (Prop.Value->Type != EJson::Object)
                    {
                        OutError = FString::Printf(TEXT("%s/%s: a property's schema must be an object"), *At, *RS::Json::KeyString(Prop.Key));
                        return false;
                    }
                    if (!AuditNode(Prop.Value->AsObject(), At + TEXT("/") + RS::Json::KeyString(Prop.Key), RefResolves, OutError)) { return false; }
                }
            }
            else if (Key == TEXT("required"))
            {
                if (V->Type != EJson::Array) { OutError = At + TEXT(": 'required' must be an array of names"); return false; }
                for (const TSharedPtr<FJsonValue>& Name : V->AsArray())
                {
                    if (Name->Type != EJson::String) { OutError = At + TEXT(": 'required' must be an array of names"); return false; }
                }
            }
            else if (Key == TEXT("$ref"))
            {
                FString Ref;
                if (V->Type != EJson::String || !V->TryGetString(Ref) || !RefResolves(Ref))
                {
                    OutError = FString::Printf(TEXT("%s: '$ref' must name a schema under #/definitions/ that exists"), *At);
                    return false;
                }
            }
            else if (Key == TEXT("additionalProperties"))
            {
                if (V->Type != EJson::Boolean)
                {
                    OutError = At + TEXT(": 'additionalProperties' must be true or false (a schema there is not implemented)");
                    return false;
                }
            }
            else if (Key == TEXT("items"))
            {
                if (V->Type != EJson::Object)
                {
                    OutError = At + TEXT(": 'items' must be one schema (a tuple of schemas is not implemented)");
                    return false;
                }
                if (!AuditNode(V->AsObject(), At, RefResolves, OutError)) { return false; }
            }
            else if (Key == TEXT("enum"))
            {
                if (V->Type != EJson::Array || V->AsArray().Num() == 0) { OutError = At + TEXT(": 'enum' must be a non-empty array"); return false; }
            }
            else if (Key == TEXT("minimum") || Key == TEXT("maximum") || Key == TEXT("exclusiveMinimum"))
            {
                if (V->Type != EJson::Number || !FMath::IsFinite(V->AsNumber()))
                {
                    OutError = FString::Printf(TEXT("%s: '%s' must be a finite number"), *At, *Key);
                    return false;
                }
            }
            else if (Key == TEXT("minLength") || Key == TEXT("minItems") || Key == TEXT("maxItems"))
            {
                if (!IsNonNegativeInteger(V)) { OutError = FString::Printf(TEXT("%s: '%s' must be a non-negative integer"), *At, *Key); return false; }
            }
            else if (Key == TEXT("oneOf"))
            {
                if (V->Type != EJson::Array || V->AsArray().Num() == 0) { OutError = At + TEXT(": 'oneOf' must be a non-empty array of schemas"); return false; }
                int32 I = 0;
                for (const TSharedPtr<FJsonValue>& Branch : V->AsArray())
                {
                    const FString BranchAt = FString::Printf(TEXT("%s/%d"), *At, I++);
                    if (Branch->Type != EJson::Object) { OutError = BranchAt + TEXT(": a oneOf branch must be a schema"); return false; }
                    if (!AuditNode(Branch->AsObject(), BranchAt, RefResolves, OutError)) { return false; }
                }
            }
            else
            {
                // ADR-0044: an unknown keyword FAILS the load — a keyword the checker skipped would pass
                // every value silently, a check the schema promises and the server does not make.
                OutError = FString::Printf(TEXT("%s: keyword '%s' is not implemented by the server's schema checker "
                    "(RsJsonSchema.h lists the ones it is); a keyword it skipped would be a check the schema promises "
                    "and the server does not make"), *At, *Key);
                return false;
            }
        }
        return true;
    }

    const TCHAR* JsonTypeName(const FJsonValue& V)
    {
        switch (V.Type)
        {
            case EJson::String:  return TEXT("a string");
            case EJson::Number:  return TEXT("a number");
            case EJson::Boolean: return TEXT("a boolean");
            case EJson::Array:   return TEXT("an array");
            case EJson::Object:  return TEXT("an object");
            default:             return TEXT("null");
        }
    }

    FString JoinPath(const FString& Path, const FString& Key)
    {
        return Path.IsEmpty() ? Key : Path + TEXT(".") + Key;
    }

    /** How a message names the value: its path, or "params" for the params object itself. */
    FString Named(const FString& Path)
    {
        return Path.IsEmpty() ? FString(TEXT("params")) : FString::Printf(TEXT("'%s'"), *Path);
    }

    FString Num(double D)
    {
        return FString::Printf(TEXT("%.15g"), D);
    }

    FString EnumText(const FJsonValue& V)
    {
        FString S;
        if (V.Type == EJson::String && V.TryGetString(S)) { return TEXT("'") + S + TEXT("'"); }
        if (V.Type == EJson::Number) { return Num(V.AsNumber()); }
        if (V.Type == EJson::Boolean) { return V.AsBool() ? TEXT("true") : TEXT("false"); }
        return TEXT("null");
    }

    bool EnumMatches(const FJsonValue& Allowed, const FJsonValue& V)
    {
        if (Allowed.Type != V.Type) { return false; }
        switch (V.Type)
        {
            // NOTE: a string enum value matches IGNORING CASE, as every handler's enum parser does
            // (ParseControlMode, ParseThermalLevelScope, FRSLandscapeGrassControl::ParseMode, ...; ADR-0044): an
            // exact match would refuse here a value the handler reads, set_environment's "Fixed" for "fixed" among them.
            case EJson::String:  return Allowed.AsString().Equals(V.AsString(), ESearchCase::IgnoreCase);
            case EJson::Number:  return Allowed.AsNumber() == V.AsNumber();
            case EJson::Boolean: return Allowed.AsBool() == V.AsBool();
            case EJson::Null:    return true;
            default:             return false;
        }
    }

    bool Invalid(FRsSchemaViolation& Out, const FString& Path, FString Message)
    {
        Out.Reason = RsReason::ParamInvalid;
        Out.Field = Path;
        Out.Message = MoveTemp(Message);
        return false;
    }
}

TSharedPtr<const FRsJsonSchema> FRsJsonSchema::Parse(const FString& Text, FString& OutError)
{
    TSharedPtr<FJsonObject> Root;
    const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
    if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
    {
        OutError = FString::Printf(TEXT("not a JSON object (%s)"), *Reader->GetErrorMessage());
        return nullptr;
    }

    TSharedRef<FRsJsonSchema> Schema = MakeShared<FRsJsonSchema>();
    Schema->Root = Root;
    const auto RefResolves = [&Schema](const FString& Ref) { return Schema->Resolve(Ref).IsValid(); };

    // The top level and each method entry are RS's own structure, not schema nodes: their keys are
    // checked too, so an unexpected one fails here rather than being skipped.
    static const TSet<FString> TopKeys = { TEXT("$schema"), TEXT("$id"), TEXT("title"), TEXT("version"),
                                           TEXT("description"), TEXT("definitions"), TEXT("methods") };
    for (const auto& KV : Root->Values)
    {
        const FString Key = RS::Json::KeyString(KV.Key);
        if (!TopKeys.Contains(Key) && !Key.StartsWith(TEXT("x-"), ESearchCase::CaseSensitive))
        {
            OutError = FString::Printf(TEXT("unexpected top-level key '%s'"), *Key);
            return nullptr;
        }
    }
    FString Version;
    if (!Root->TryGetStringField(TEXT("version"), Version) || Version.IsEmpty())
    {
        OutError = TEXT("no 'version'");
        return nullptr;
    }

    const TSharedPtr<FJsonObject>* Definitions = nullptr;
    if (Root->HasField(TEXT("definitions")))
    {
        if (!Root->TryGetObjectField(TEXT("definitions"), Definitions))
        {
            OutError = TEXT("'definitions' must be an object");
            return nullptr;
        }
        for (const auto& Def : (*Definitions)->Values)
        {
            const FString At = TEXT("#/definitions/") + RS::Json::KeyString(Def.Key);
            if (Def.Value->Type != EJson::Object) { OutError = At + TEXT(": a definition must be a schema"); return nullptr; }
            if (!AuditNode(Def.Value->AsObject(), At, RefResolves, OutError)) { return nullptr; }
        }
    }

    const TSharedPtr<FJsonObject>* Methods = nullptr;
    if (!Root->TryGetObjectField(TEXT("methods"), Methods))
    {
        OutError = TEXT("no 'methods' object");
        return nullptr;
    }
    static const TSet<FString> MethodKeys = { TEXT("description"), TEXT("params"), TEXT("returns"), TEXT("errors") };
    for (const auto& M : (*Methods)->Values)
    {
        const FString At = TEXT("#/methods/") + RS::Json::KeyString(M.Key);
        if (M.Value->Type != EJson::Object) { OutError = At + TEXT(": a method entry must be an object"); return nullptr; }
        for (const auto& KV : M.Value->AsObject()->Values)
        {
            const FString Key = RS::Json::KeyString(KV.Key);
            if (!MethodKeys.Contains(Key) && !Key.StartsWith(TEXT("x-"), ESearchCase::CaseSensitive))
            {
                OutError = FString::Printf(TEXT("%s: unexpected key '%s'"), *At, *Key);
                return nullptr;
            }
            if (Key == TEXT("params") || Key == TEXT("returns"))
            {
                if (KV.Value->Type != EJson::Object) { OutError = FString::Printf(TEXT("%s/%s: must be a schema"), *At, *Key); return nullptr; }
                if (!AuditNode(KV.Value->AsObject(), At + TEXT("/") + Key, RefResolves, OutError)) { return nullptr; }
            }
        }
    }
    return Schema;
}

TSharedPtr<const FRsJsonSchema> FRsJsonSchema::LoadFile(const FString& Path, FString& OutError)
{
    FString Text;
    if (!FFileHelper::LoadFileToString(Text, *Path))
    {
        OutError = FString::Printf(TEXT("%s: cannot be read (missing?)"), *Path);
        return nullptr;
    }
    FString Why;
    TSharedPtr<const FRsJsonSchema> Schema = Parse(Text, Why);
    if (!Schema.IsValid()) { OutError = FString::Printf(TEXT("%s: %s"), *Path, *Why); }
    return Schema;
}

FString FRsJsonSchema::DefaultPath()
{
    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("RealisticSensors"));
    return Plugin.IsValid() ? FPaths::Combine(Plugin->GetBaseDir(), TEXT("Schema"), TEXT("rs_api.schema.json")) : FString();
}

FString FRsJsonSchema::GetVersion() const
{
    return Root->GetStringField(TEXT("version"));
}

bool FRsJsonSchema::HasMethod(const FString& Method) const
{
    // NOTE: with case, as JSON-RPC names are: FJsonObject's keys ignore case, so its own lookup
    // would hand "Start_Recording" start_recording's entry. The key is compared exactly here, and
    // CheckParams / CheckResult (which look the entry up again, ignoring case) only run on a name
    // this found. Test: RealisticSensors.Api.Dispatch.MethodNamesMatchCase.
    const TSharedPtr<FJsonObject>* Methods = nullptr;
    if (!Root->TryGetObjectField(TEXT("methods"), Methods)) { return false; }
    // NOTE: `const auto&`, not TPair<FString, ...>: UE 5.8's keys are UE::FSharedString, and a named
    // FString pair copies every key (fatal under clang's -Wrange-loop-construct; JsonConfigApply.cpp).
    // Whole, both sides (RS::Json::KeyString): Strcmp stops at a NUL, so "get_context\u0000x" matched.
    for (const auto& Entry : (*Methods)->Values)
    {
        if (RS::Json::KeyString(Entry.Key).Equals(Method, ESearchCase::CaseSensitive))
        {
            return Entry.Value.IsValid() && Entry.Value->Type == EJson::Object;
        }
    }
    return false;
}

TSharedPtr<FJsonObject> FRsJsonSchema::Resolve(const FString& Ref) const
{
    static const FString Prefix = TEXT("#/definitions/");
    const TSharedPtr<FJsonObject>* Definitions = nullptr;
    const TSharedPtr<FJsonObject>* Node = nullptr;
    if (!Ref.StartsWith(Prefix, ESearchCase::CaseSensitive) || !Root->TryGetObjectField(TEXT("definitions"), Definitions)
        || !(*Definitions)->TryGetObjectField(Ref.RightChop(Prefix.Len()), Node))
    {
        return nullptr;
    }
    return *Node;
}

bool FRsJsonSchema::CheckParams(const FString& Method, const TSharedPtr<FJsonObject>& Params, FRsSchemaViolation& Out) const
{
    const TSharedPtr<FJsonObject> Entry = Root->GetObjectField(TEXT("methods"))->GetObjectField(Method);
    const TSharedPtr<FJsonObject> Object = Params.IsValid() ? Params : MakeShared<FJsonObject>();
    const TSharedPtr<FJsonObject>* ParamsNode = nullptr;
    if (!Entry->TryGetObjectField(TEXT("params"), ParamsNode))
    {
        // No params schema: the method takes none.
        static const TSharedPtr<FJsonObject> NoParams = []
        {
            TSharedPtr<FJsonObject> N = MakeShared<FJsonObject>();
            N->SetStringField(TEXT("type"), TEXT("object"));
            N->SetBoolField(TEXT("additionalProperties"), false);
            return N;
        }();
        return CheckObject(NoParams, Object, FString(), 0, /*bReply*/ false, Out);
    }
    return CheckValue(*ParamsNode, MakeShared<FJsonValueObject>(Object), FString(), 0, /*bReply*/ false, Out);
}

bool FRsJsonSchema::CheckResult(const FString& Method, const TSharedPtr<FJsonObject>& Result, FRsSchemaViolation& Out) const
{
    const TSharedPtr<FJsonObject> Entry = Root->GetObjectField(TEXT("methods"))->GetObjectField(Method);
    const TSharedPtr<FJsonObject>* ReturnsNode = nullptr;
    if (!Result.IsValid() || !Entry->TryGetObjectField(TEXT("returns"), ReturnsNode))
    {
        return true;   // no reply (the dispatcher's no_result), or a method that declares no returns
    }
    return CheckValue(*ReturnsNode, MakeShared<FJsonValueObject>(Result), TEXT("result"), 0, /*bReply*/ true, Out);
}

bool FRsJsonSchema::CheckErrorData(const TSharedPtr<FJsonObject>& Data, FRsSchemaViolation& Out) const
{
    const TSharedPtr<FJsonObject> Node = Resolve(TEXT("#/definitions/error_data"));
    if (!Data.IsValid() || !Node.IsValid())
    {
        return true;   // no data, or a schema that gives no shape for it
    }
    return CheckValue(Node, MakeShared<FJsonValueObject>(Data), TEXT("error.data"), 0, /*bReply*/ true, Out);
}

bool FRsJsonSchema::CheckValue(const TSharedPtr<FJsonObject>& Node, const TSharedPtr<FJsonValue>& Value, const FString& Path,
                               int32 Depth, bool bReply, FRsSchemaViolation& Out) const
{
    if (Depth > MaxDepth) { return Invalid(Out, Path, FString::Printf(TEXT("%s is nested too deep"), *Named(Path))); }

    // A REPLY's non-finite number is checked as what it goes out as: RS::Json::Serialize writes it
    // as `null` (the owner's decision, 2026-11-01). So it passes only where the schema allows null —
    // get_thermal_inputs' inputs, outputs and provenance, which exist to show a bad input — and is a loud
    // reply_schema anywhere the schema says number, which there is a bug signal. Params keep the
    // finite-number rule below.
    if (bReply && Value->Type == EJson::Number && !FMath::IsFinite(Value->AsNumber()))
    {
        if (CheckValue(Node, MakeShared<FJsonValueNull>(), Path, Depth, bReply, Out)) { return true; }
        Out.Message += FString::Printf(TEXT(" (the reply's value is %s, which goes out as null)"), *Num(Value->AsNumber()));
        return false;
    }

    FString Ref;
    if (Node->TryGetStringField(TEXT("$ref"), Ref) && !CheckValue(Resolve(Ref), Value, Path, Depth + 1, bReply, Out))
    {
        return false;
    }

    FString Type;
    if (Node->TryGetStringField(TEXT("type"), Type))
    {
        bool bFits = false;
        if (Type == TEXT("number") || Type == TEXT("integer"))
        {
            bFits = Value->Type == EJson::Number;
            // NOTE: JSON cannot carry NaN or an infinity, but UE's JSON reader turns an overflowing
            // literal (1e999) into an infinity. A handler that cast it to float or int32 would get a
            // value nobody sent: refused here, as not a finite number. (Params only: a reply's
            // non-finite number was checked as null above.)
            if (bFits && !FMath::IsFinite(Value->AsNumber()))
            {
                return Invalid(Out, Path, FString::Printf(TEXT("%s must be a finite number"), *Named(Path)));
            }
            if (bFits && Type == TEXT("integer") && Value->AsNumber() != FMath::FloorToDouble(Value->AsNumber()))
            {
                return Invalid(Out, Path, FString::Printf(TEXT("%s must be an integer, got %s"), *Named(Path), *Num(Value->AsNumber())));
            }
        }
        else if (Type == TEXT("string"))  { bFits = Value->Type == EJson::String; }
        else if (Type == TEXT("boolean")) { bFits = Value->Type == EJson::Boolean; }
        else if (Type == TEXT("object"))  { bFits = Value->Type == EJson::Object; }
        else if (Type == TEXT("array"))   { bFits = Value->Type == EJson::Array; }
        else if (Type == TEXT("null"))    { bFits = Value->Type == EJson::Null; }
        if (!bFits)
        {
            return Invalid(Out, Path, FString::Printf(TEXT("%s must be %s %s, got %s"), *Named(Path),
                (Type == TEXT("array") || Type == TEXT("object") || Type == TEXT("integer")) ? TEXT("an") : TEXT("a"),
                *Type, JsonTypeName(*Value)));
        }
    }

    const TArray<TSharedPtr<FJsonValue>>* Enum = nullptr;
    if (Node->TryGetArrayField(TEXT("enum"), Enum))
    {
        bool bAny = false;
        TArray<FString> Names;
        for (const TSharedPtr<FJsonValue>& Allowed : *Enum)
        {
            bAny = bAny || EnumMatches(*Allowed, *Value);
            Names.Add(EnumText(*Allowed));
        }
        if (!bAny)
        {
            return Invalid(Out, Path, FString::Printf(TEXT("%s is %s, not one of: %s"), *Named(Path), *EnumText(*Value),
                *FString::Join(Names, TEXT(", "))));
        }
    }

    if (Value->Type == EJson::Number)
    {
        const double D = Value->AsNumber();
        double Bound = 0.0;
        if (Node->TryGetNumberField(TEXT("minimum"), Bound) && D < Bound)
        {
            return Invalid(Out, Path, FString::Printf(TEXT("%s is %s, below its minimum %s"), *Named(Path), *Num(D), *Num(Bound)));
        }
        if (Node->TryGetNumberField(TEXT("exclusiveMinimum"), Bound) && !(D > Bound))
        {
            return Invalid(Out, Path, FString::Printf(TEXT("%s is %s; it must be greater than %s"), *Named(Path), *Num(D), *Num(Bound)));
        }
        if (Node->TryGetNumberField(TEXT("maximum"), Bound) && D > Bound)
        {
            return Invalid(Out, Path, FString::Printf(TEXT("%s is %s, above its maximum %s"), *Named(Path), *Num(D), *Num(Bound)));
        }
    }

    if (Value->Type == EJson::String)
    {
        double MinLength = 0.0;
        // NOTE: Len() counts UTF-16 code units, JSON Schema counts code points; they differ only for
        // characters outside the BMP, and only for a minLength above 1. The schema uses minLength 1.
        if (Node->TryGetNumberField(TEXT("minLength"), MinLength) && Value->AsString().Len() < MinLength)
        {
            return Invalid(Out, Path, FString::Printf(TEXT("%s must be at least %s character(s) long"), *Named(Path), *Num(MinLength)));
        }
    }

    if (Value->Type == EJson::Object && !CheckObject(Node, Value->AsObject(), Path, Depth, bReply, Out))
    {
        return false;
    }

    if (Value->Type == EJson::Array)
    {
        const TArray<TSharedPtr<FJsonValue>>& Items = Value->AsArray();
        double Bound = 0.0;
        if (Node->TryGetNumberField(TEXT("minItems"), Bound) && Items.Num() < Bound)
        {
            return Invalid(Out, Path, FString::Printf(TEXT("%s has %d item(s); it takes at least %s"), *Named(Path), Items.Num(), *Num(Bound)));
        }
        if (Node->TryGetNumberField(TEXT("maxItems"), Bound) && Items.Num() > Bound)
        {
            return Invalid(Out, Path, FString::Printf(TEXT("%s has %d item(s); it takes at most %s"), *Named(Path), Items.Num(), *Num(Bound)));
        }
        const TSharedPtr<FJsonObject>* ItemNode = nullptr;
        if (Node->TryGetObjectField(TEXT("items"), ItemNode))
        {
            for (int32 I = 0; I < Items.Num(); ++I)
            {
                if (!CheckValue(*ItemNode, Items[I], FString::Printf(TEXT("%s[%d]"), *Path, I), Depth + 1, bReply, Out)) { return false; }
            }
        }
    }

    const TArray<TSharedPtr<FJsonValue>>* OneOf = nullptr;
    if (Node->TryGetArrayField(TEXT("oneOf"), OneOf))
    {
        int32 Matches = 0;
        FRsSchemaViolation First;
        for (const TSharedPtr<FJsonValue>& Branch : *OneOf)
        {
            FRsSchemaViolation Scratch;
            if (CheckValue(Branch->AsObject(), Value, Path, Depth + 1, bReply, Scratch)) { ++Matches; }
            else if (First.Message.IsEmpty()) { First = MoveTemp(Scratch); }
        }
        if (Matches == 0)
        {
            return Invalid(Out, Path, FString::Printf(TEXT("%s matches none of its %d alternatives (the first: %s)"),
                *Named(Path), OneOf->Num(), *First.Message));
        }
        if (Matches > 1)
        {
            return Invalid(Out, Path, FString::Printf(TEXT("%s matches %d of its %d alternatives; it must match exactly one"),
                *Named(Path), Matches, OneOf->Num()));
        }
    }
    return true;
}

bool FRsJsonSchema::CheckObject(const TSharedPtr<FJsonObject>& Node, const TSharedPtr<FJsonObject>& Object, const FString& Path,
                                int32 Depth, bool bReply, FRsSchemaViolation& Out) const
{
    const TSharedPtr<FJsonObject>* PropsPtr = nullptr;
    const TSharedPtr<FJsonObject> Props = Node->TryGetObjectField(TEXT("properties"), PropsPtr) ? *PropsPtr : nullptr;

    // NOTE: property names match IGNORING CASE (ADR-0044). FJsonObject's field lookup ignores case, so a handler
    // reading "tick_policy" reads a "Tick_Policy" key too; an exact match here would let that key
    // past its property's checks (in an open object) while the handler still read it. A violation's
    // field is spelled as the schema spells the property.
    bool bAdditional = true;
    if (Node->TryGetBoolField(TEXT("additionalProperties"), bAdditional) && !bAdditional)
    {
        // NOTE: each key at its full length (RS::Json::KeyString): UE 5.8's reader keeps a \u0000 inside a key,
        // and "clear\u0000x" cut at the NUL was `clear`, a declared property. Whole, it is unknown, and named
        // with the escape it was sent as (KeyForMessage). Test: Api.Schema.Checker.EachKeywordRefuses.
        TArray<FString> Unknown;
        for (const auto& KV : Object->Values)
        {
            const FString Key = RS::Json::KeyString(KV.Key);
            if (!Props.IsValid() || !Props->HasField(Key)) { Unknown.Add(JoinPath(Path, RS::Json::KeyForMessage(Key))); }
        }
        if (Unknown.Num() > 0)
        {
            Unknown.Sort();
            TArray<FString> Accepted;
            if (Props.IsValid()) { for (const auto& KV : Props->Values) { Accepted.Add(RS::Json::KeyString(KV.Key)); } }
            Accepted.Sort();
            Out.Reason = RsReason::UnknownParam;
            Out.Field = Unknown[0];
            Out.Message = bReply
                ? FString::Printf(TEXT("undeclared member%s '%s' (the schema declares: %s)"),
                    Unknown.Num() > 1 ? TEXT("s") : TEXT(""), *FString::Join(Unknown, TEXT("', '")),
                    Accepted.Num() > 0 ? *FString::Join(Accepted, TEXT(", ")) : TEXT("none"))
                : FString::Printf(TEXT("unknown parameter%s '%s' (accepts: %s)"),
                    Unknown.Num() > 1 ? TEXT("s") : TEXT(""), *FString::Join(Unknown, TEXT("', '")),
                    Accepted.Num() > 0 ? *FString::Join(Accepted, TEXT(", ")) : TEXT("no params"));
            return false;
        }
    }

    const TArray<TSharedPtr<FJsonValue>>* Required = nullptr;
    if (Node->TryGetArrayField(TEXT("required"), Required))
    {
        for (const TSharedPtr<FJsonValue>& Name : *Required)
        {
            if (!Object->HasField(Name->AsString()))
            {
                // The schema's spelling, when it declares the property (it always does today).
                Out.Reason = RsReason::ParamMissing;
                Out.Field = JoinPath(Path, Name->AsString());
                Out.Message = FString::Printf(TEXT("'%s' is required"), *Out.Field);
                return false;
            }
        }
    }

    if (Props.IsValid())
    {
        for (const auto& KV : Props->Values)
        {
            const FString Name = RS::Json::KeyString(KV.Key);
            if (const TSharedPtr<FJsonValue> V = Object->TryGetField(Name))
            {
                if (!CheckValue(KV.Value->AsObject(), V, JoinPath(Path, Name), Depth + 1, bReply, Out)) { return false; }
            }
        }
    }
    return true;
}
