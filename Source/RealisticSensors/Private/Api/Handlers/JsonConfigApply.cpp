// JsonConfigApply.cpp
//
// A sensor's JSON config applied by reflection (attach_sensor's and configure_sensor's `config`):
// the property-path walk, the JSON-to-property writes, and ApplyJsonConfig's all-or-nothing
// refusals. The sensor handlers call it through Api/Handlers/RsApiHandlers.h.

#include "Api/Handlers/RsApiHandlers.h"

#include "Api/SensorApiReasons.h"   // RsReason — every error.data.reason this file sends
#include "Api/SensorApiSubsystem.h"   // RpcPathRule, IsRpcSubfolder: the path rule

#include "Components/SceneComponent.h"
#include "LiDARSensors/LiDARSensor.h"   // FollowLabelSwitch after a write
#include "Core/RsJson.h"   // RS::Json::KeyString, KeyForMessage — a config key with a NUL inside it, kept whole
#include "Core/SensorBase.h"
#include "Core/SensorInterfaceUtils.h"   // ChangeSessionFixedField — configure_sensor's session-fixed refusal
#include "UObject/UnrealType.h"

namespace RsApiHandlers
{
namespace
{
    // ---- Property reflection: flat + nested struct paths, whole arrays ----
    //
    // Walks dotted paths like "Config.NETD_C" through FStructProperty members until it reaches
    // the property to set: a scalar (number, bool, string, name, enum, object reference by asset
    // path), or a TArray, which a JSON array REPLACES whole (ApplyJsonArrayToProperty) — an
    // AUTHORED array (editable, not transient) of a sensor that is NOT initialized, its elements
    // of the JSON type their property takes.
    // NOT supported, by decision: an indexed path ("Outputs[1].bEnabled") — an array is set as
    // one value or not at all, so a client always states the whole list it means; and a struct
    // set whole from a JSON object at the END of a path (name its members by path). Sets and
    // maps are not supported either.
    // DEBT: a scalar at the END of a path is still set with FJsonValue's coercions (a string
    // for a number property becomes 0 and is reported applied). Inside an array element the
    // JSON type must fit (JsonTypeFitsProperty); the proper version applies that rule to the
    // scalar path too, which changes what existing configs are accepted.

    /** The property of Struct a config key (or a path segment) names, or null.
     *  NOTE: a name holding a NUL names none. Every config key is read whole (RS::Json::KeyString: UE 5.8's
     *  reader keeps a \u0000 inside a key), but FName(*Name) would cut it at the NUL again, and
     *  "ImageWidth\u0000x" would set ImageWidth past every check made on the whole key (the routing key,
     *  the path rule). Test: RealisticSensors.Api.ConfigSetsWholeArrays. */
    FProperty* FindPropertyByJsonName(const UStruct* Struct, const FString& Name)
    {
        for (int32 i = 0; i < Name.Len(); ++i)
        {
            if (Name[i] == 0) { return nullptr; }
        }
        return Struct->FindPropertyByName(FName(*Name));
    }

    /** Resolve a dotted property path on the object, returning the leaf
     *  property and the address of its containing memory. Returns null on
     *  failure (path doesn't exist or hits an unsupported intermediate). */
    FProperty* ResolvePropertyPath(UObject* RootObj, const FString& DottedPath, void*& OutAddr)
    {
        OutAddr = nullptr;
        if (!RootObj || DottedPath.IsEmpty()) { return nullptr; }

        TArray<FString> Segments;
        DottedPath.ParseIntoArray(Segments, TEXT("."), /*CullEmpty*/ true);
        if (Segments.Num() == 0) { return nullptr; }

        UStruct* CurrentStruct = RootObj->GetClass();
        void* CurrentAddr = RootObj;

        for (int32 i = 0; i < Segments.Num(); ++i)
        {
            FProperty* Prop = FindPropertyByJsonName(CurrentStruct, Segments[i]);
            if (!Prop) { return nullptr; }

            void* PropAddr = Prop->ContainerPtrToValuePtr<void>(CurrentAddr);

            if (i == Segments.Num() - 1)
            {
                OutAddr = PropAddr;
                return Prop;
            }

            // Intermediate must be a struct property; descend into it.
            FStructProperty* StructProp = CastField<FStructProperty>(Prop);
            if (!StructProp) { return nullptr; }
            CurrentStruct = StructProp->Struct;
            CurrentAddr = PropAddr;
        }
        return nullptr;
    }

    /** Resolve a UEnum value from a string in any accepted form, or INDEX_NONE:
     *    1. as-is — UE's fully-qualified "EThermalSourceMode::Material"
     *    2. strip a "Foo." or "Foo::" prefix, re-qualify with this enum's name —
     *       handles "ThermalSourceMode.Material" (Python setup_stage.py style) and bare "Material".
     *  NOTE: only a value's CURRENT name is accepted. The engine's name lookup also follows the enum value redirects
     *  of Config/DefaultRealisticSensors.ini, which exist so an old saved ASSET loads; a caller that sends a deleted
     *  name is refused instead (RS ADR-0039, ADR-0057). Test: RealisticSensors.Thermal.SourceMode.RpcRefusesOldName. */
    int64 ResolveEnumValueByString(UEnum* En, const FString& S)
    {
        if (!En) { return INDEX_NONE; }
        FString Member = S;
        int32 DotIdx = INDEX_NONE;
        if (Member.FindLastChar(TEXT('.'), DotIdx))
        {
            Member = Member.Mid(DotIdx + 1);
        }
        else
        {
            const int32 ColonColonIdx = Member.Find(TEXT("::"));
            if (ColonColonIdx != INDEX_NONE) { Member = Member.Mid(ColonColonIdx + 2); }
        }
        int64 V = En->GetValueByNameString(S);
        if (V == INDEX_NONE)
        {
            V = En->GetValueByNameString(FString::Printf(TEXT("%s::%s"), *En->GetName(), *Member));
        }
        if (V != INDEX_NONE && !En->GetNameStringByValue(V).Equals(Member, ESearchCase::IgnoreCase))
        {
            return INDEX_NONE;   // reached through a redirect only: a deleted name
        }
        return V;
    }

    bool ApplyJsonValueToProperty(FProperty* Prop, void* Addr, const TSharedPtr<FJsonValue>& Val);

    /** Is the JSON value of the TYPE the property takes? A number for a numeric property, a
     *  boolean for a bool, a string for a string / name / enum (a TEnumAsByte byte takes a string
     *  or a number), a string or the {"type":"asset","value":...} object for an object reference.
     *  Arrays and structs judge themselves. Asked for array elements: FJsonValue's accessors
     *  COERCE ("abc" as a number is 0, with an Error in the log), so without this an element
     *  with a mistyped member was built with a zero or a false and reported applied. */
    bool JsonTypeFitsProperty(const FProperty* Prop, const FJsonValue& Val)
    {
        const EJson Type = Val.Type;
        if (CastField<FBoolProperty>(Prop)) { return Type == EJson::Boolean; }
        if (const FByteProperty* Byte = CastField<FByteProperty>(Prop))
        {
            return Type == EJson::Number || (Type == EJson::String && Byte->GetIntPropertyEnum() != nullptr);
        }
        if (CastField<FEnumProperty>(Prop)) { return Type == EJson::String; }
        if (CastField<FNumericProperty>(Prop)) { return Type == EJson::Number; }
        if (CastField<FStrProperty>(Prop) || CastField<FNameProperty>(Prop)) { return Type == EJson::String; }
        if (CastField<FObjectPropertyBase>(Prop)) { return Type == EJson::String || Type == EJson::Object; }
        return true;
    }

    /** Apply one JSON value to an ELEMENT of an array, or to a member of one: everything
     *  ApplyJsonValueToProperty sets — when the JSON type fits the property
     *  (JsonTypeFitsProperty) — and a struct from a JSON object — each key a member of the
     *  struct by its property name, applied the same way (so nested structs and nested arrays
     *  work); a member the object does not name keeps the struct's default. False when anything
     *  in it cannot be applied: not an object, an unknown member, a member value of the wrong
     *  JSON type or one that is refused. */
    bool ApplyJsonValueToElement(FProperty* Prop, void* Addr, const TSharedPtr<FJsonValue>& Val)
    {
        if (!Prop || !Addr || !Val.IsValid()) { return false; }

        if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
        {
            if (Val->Type != EJson::Object || !Val->AsObject().IsValid()) { return false; }
            for (const auto& KV : Val->AsObject()->Values)
            {
                FProperty* Member = FindPropertyByJsonName(StructProp->Struct, RS::Json::KeyString(KV.Key));
                if (!Member || !ApplyJsonValueToElement(Member, Member->ContainerPtrToValuePtr<void>(Addr), KV.Value))
                {
                    return false;
                }
            }
            return true;
        }
        return JsonTypeFitsProperty(Prop, *Val) && ApplyJsonValueToProperty(Prop, Addr, Val);
    }

    /** Replace a whole TArray from a JSON array: emptied and rebuilt, one element a JSON element
     *  (ApplyJsonValueToElement). There is no way to set ONE element — see the section comment.
     *  NOTE: all or nothing. The new array is built aside and copied over the property only when
     *  every element applied; one element that does not (an unknown enum name, an unknown struct
     *  member, an asset that does not load) leaves the property exactly as it was and the path does
     *  not apply (attach_sensor and configure_sensor refuse the call) — never a half-built array,
     *  which would read as a configured sensor.
     *  A JSON value that is not an array is refused the same way.
     *  NOTE: only an array meant to be AUTHORED — editable (CPF_Edit) and not transient. Reflection
     *  also reaches the arrays a sensor keeps for itself: `{"CaptureComponents": []}` emptied
     *  the cube's face captures, which its capture loop indexes by face, and thermal's
     *  ActorMIDBindings the same way. Those are refused.
     *  Tests: RealisticSensors.Api.ConfigSetsWholeArrays, .ConfigArrayRules. */
    bool ApplyJsonArrayToProperty(const FArrayProperty* ArrayProp, void* Addr, const TSharedPtr<FJsonValue>& Val)
    {
        if (Val->Type != EJson::Array) { return false; }
        if (!ArrayProp->HasAnyPropertyFlags(CPF_Edit) || ArrayProp->HasAnyPropertyFlags(CPF_Transient)) { return false; }

        void* Scratch = FMemory::Malloc(ArrayProp->GetSize(), ArrayProp->GetMinAlignment());
        ArrayProp->InitializeValue(Scratch);
        bool bApplied = true;
        {
            FScriptArrayHelper Built(ArrayProp, Scratch);
            for (const TSharedPtr<FJsonValue>& Element : Val->AsArray())
            {
                const int32 Index = Built.AddValue();
                if (!ApplyJsonValueToElement(ArrayProp->Inner, Built.GetRawPtr(Index), Element))
                {
                    bApplied = false;
                    break;
                }
            }
        }
        if (bApplied)
        {
            ArrayProp->CopyCompleteValue(Addr, Scratch);
        }
        ArrayProp->DestroyValue(Scratch);
        FMemory::Free(Scratch);
        return bApplied;
    }

    /** Apply one JSON value to a resolved property. Returns true if applied. */
    bool ApplyJsonValueToProperty(FProperty* Prop, void* Addr, const TSharedPtr<FJsonValue>& Val)
    {
        if (!Prop || !Addr || !Val.IsValid()) { return false; }

        if (const auto* P = CastField<FArrayProperty>(Prop))
        {
            return ApplyJsonArrayToProperty(P, Addr, Val);
        }
        if (auto* P = CastField<FFloatProperty>(Prop))
        {
            float F = 0.0f;
            if (!ToFiniteFloat(Val->AsNumber(), F)) { return false; }   // 1e39 would be stored as inf
            P->SetPropertyValue(Addr, F);
            return true;
        }
        if (auto* P = CastField<FDoubleProperty>(Prop))
        {
            P->SetFloatingPointPropertyValue(Addr, Val->AsNumber());
            return true;
        }
        if (auto* P = CastField<FIntProperty>(Prop))
        {
            P->SetIntPropertyValue(Addr, static_cast<int64>(Val->AsNumber()));
            return true;
        }
        if (auto* P = CastField<FBoolProperty>(Prop))
        {
            P->SetPropertyValue(Addr, Val->AsBool());
            return true;
        }
        if (auto* P = CastField<FStrProperty>(Prop))
        {
            P->SetPropertyValue(Addr, Val->AsString());
            return true;
        }
        if (auto* P = CastField<FNameProperty>(Prop))
        {
            P->SetPropertyValue(Addr, FName(*Val->AsString()));
            return true;
        }
        if (auto* P = CastField<FByteProperty>(Prop))
        {
            // A TEnumAsByte<...> (e.g. USceneCaptureComponent2D::ProjectionType) reflects as a
            // byte property WITH an associated UEnum — NOT an FEnumProperty. When the JSON value
            // is a STRING it must be resolved by enum name; the raw-number path below would coerce
            // the string to 0 and silently select member 0 (e.g. ProjectionType→Perspective — this
            // was the S11 reattach snow-line defect). A JSON number is the raw byte.
            if (UEnum* En = P->GetIntPropertyEnum())
            {
                if (Val->Type == EJson::String)
                {
                    const int64 V = ResolveEnumValueByString(En, Val->AsString());
                    if (V == INDEX_NONE) { return false; }
                    P->SetPropertyValue(Addr, static_cast<uint8>(V));
                    return true;
                }
            }
            P->SetPropertyValue(Addr, static_cast<uint8>(Val->AsNumber()));
            return true;
        }
        if (auto* P = CastField<FEnumProperty>(Prop))
        {
            const int64 V = ResolveEnumValueByString(P->GetEnum(), Val->AsString());
            if (V != INDEX_NONE)
            {
                P->GetUnderlyingProperty()->SetIntPropertyValue(Addr, V);
                return true;
            }
        }
        if (auto* P = CastField<FObjectPropertyBase>(Prop))
        {
            // Asset/object reference by path. Accepts a bare string path OR the
            // {"type":"asset","value":"/path"} explicit form (matches rs_property_paths.py,
            // so one stage.json works for both the editor bake path and this RPC path).
            FString Path;
            if (Val->Type == EJson::String)
            {
                Path = Val->AsString();
            }
            else if (Val->Type == EJson::Object && Val->AsObject().IsValid())
            {
                Val->AsObject()->TryGetStringField(TEXT("value"), Path);
            }
            Path.TrimStartAndEndInline();
            if (Path.IsEmpty())
            {
                P->SetObjectPropertyValue(Addr, nullptr);  // explicit clear
                return true;
            }
            UObject* Loaded = StaticLoadObject(P->PropertyClass, nullptr, *Path);
            if (!Loaded)
            {
                UE_LOG(LogRsApiHandlers, Warning,
                    TEXT("attach_sensor: asset %s failed to load for object property"), *Path);
                return false;
            }
            P->SetObjectPropertyValue(Addr, Loaded);
            return true;
        }
        return false;
    }

    /** The -32004 config_path_invalid refusal (attach_sensor and configure_sensor: any path that does not
     *  apply): data.field the first path that did not apply, data.fields every one, each as "config.<key>".
     *  @param Invalid  The config keys that would not apply, in call order; not empty.
     *  @param What     The message's opening: what the call did about them. */
    FRsRpcError ConfigPathInvalid(const TArray<FString>& Invalid, const FString& What)
    {
        FRsRpcError Error(RsErr_PropertyPathInvalid,
            FString::Printf(TEXT("%s; did not apply: %s"), *What, *FString::Join(Invalid, TEXT(", "))),
            RsReason::ConfigPathInvalid, TEXT("config.") + Invalid[0]);
        TArray<TSharedPtr<FJsonValue>> Fields;
        for (const FString& S : Invalid) { Fields.Add(MakeShared<FJsonValueString>(TEXT("config.") + S)); }
        Error.Data->SetArrayField(TEXT("fields"), Fields);
        return Error;
    }

    /** Would ApplyJsonValueToProperty apply Val to Prop? Decided by applying it to a scratch value of the
     *  property's type, which is then destroyed: the one conversion decides, so the check cannot drift from
     *  the write (an enum name, an asset that loads, a float that fits, every array element). Nothing of
     *  the target is touched. */
    bool JsonValueApplies(FProperty* Prop, const TSharedPtr<FJsonValue>& Val)
    {
        if (!Prop || !Val.IsValid()) { return false; }
        void* Scratch = FMemory::Malloc(Prop->GetSize(), Prop->GetMinAlignment());
        FMemory::Memzero(Scratch, Prop->GetSize());   // a bitfield bool's InitializeValue clears only its bit
        Prop->InitializeValue(Scratch);
        const bool bApplies = ApplyJsonValueToProperty(Prop, Scratch, Val);
        Prop->DestroyValue(Scratch);
        FMemory::Free(Scratch);
        return bApplies;
    }

    /** The object a JSON value would set Prop to (ApplyJsonValueToProperty on a scratch value: the one
     *  conversion — a path StaticLoadObject resolves, the {"type":"asset"} form, "" for none). False when
     *  it would not apply. */
    bool JsonValueAsObject(FObjectPropertyBase* Prop, const TSharedPtr<FJsonValue>& Val, UObject*& OutObject)
    {
        OutObject = nullptr;
        if (!Prop || !Val.IsValid()) { return false; }
        void* Scratch = FMemory::Malloc(Prop->GetSize(), Prop->GetMinAlignment());
        Prop->InitializeValue(Scratch);
        const bool bApplies = ApplyJsonValueToProperty(Prop, Scratch, Val);
        if (bApplies) { OutObject = Prop->GetObjectPropertyValue(Scratch); }
        Prop->DestroyValue(Scratch);
        FMemory::Free(Scratch);
        return bApplies;
    }

    /** The path rule (USensorApiSubsystem::RpcPathRule) on one value bound for Prop, and on every value inside it that
     *  a write would reach: an array's elements, a struct element's members (ApplyJsonValueToElement). Testbed 2.3 step 1
     *  fix round: configure_sensor set CommonSettings.OutputPath to a UNC path and Outputs.Subfolder to `../../x`, so a
     *  sensor wrote outside the output roots its session was confined to.
     *  @param Prop  The property the value is written to.
     *  @param Val   The JSON value.
     *  @param Key   The config key the value belongs to (data.field is "config.<Key>").
     *  @param What  Where the value is inside the key, for the message ("Outputs[0].Subfolder").
     *  @return The -32602 refusal — config_key_not_settable for a Refused property, param_invalid for a Subfolder value
     *          that leaves the sensor's folder — or unset. */
    TOptional<FRsRpcError> FindPathRefusal(const FProperty* Prop, const TSharedPtr<FJsonValue>& Val,
                                           const FString& Key, const FString& What)
    {
        if (!Prop || !Val.IsValid()) { return {}; }
        switch (USensorApiSubsystem::RpcPathRule(Prop))
        {
            case ERsRpcPathRule::Refused:
                return FRsRpcError(RsErr_InvalidParams,
                    FString::Printf(TEXT("config key '%s' is not settable by config: '%s' names a file or folder, which an RPC "
                        "caller does not set on a sensor — output folders are set by start_recording's and attach_controller's "
                        "output_path, inside the server's output roots; nothing was applied"), *Key, *What),
                    RsReason::ConfigKeyNotSettable, TEXT("config.") + Key);
            case ERsRpcPathRule::Subfolder:
                // A JSON string is the value written; another JSON type converts to text that has no separator.
                if (Val->Type == EJson::String && !USensorApiSubsystem::IsRpcSubfolder(Val->AsString()))
                {
                    return FRsRpcError(RsErr_InvalidParams,
                        FString::Printf(TEXT("config key '%s': %s '%s' is not a folder below the sensor's own: it must be "
                            "empty or plain folder names joined by '/' (FSensorExportUtils::IsSafePathName each: no '.' or "
                            "'..', no drive, UNC or leading separator, no spaces, trailing '.' or device names); nothing was "
                            "applied"), *Key, *What, *Val->AsString()),
                        RsReason::ParamInvalid, TEXT("config.") + Key);
                }
                break;
            case ERsRpcPathRule::None:
                break;
        }
        if (const FArrayProperty* Array = CastField<FArrayProperty>(Prop); Array && Val->Type == EJson::Array)
        {
            const TArray<TSharedPtr<FJsonValue>>& Elements = Val->AsArray();
            for (int32 i = 0; i < Elements.Num(); ++i)
            {
                if (TOptional<FRsRpcError> E = FindPathRefusal(Array->Inner, Elements[i], Key, FString::Printf(TEXT("%s[%d]"), *What, i)))
                {
                    return E;
                }
            }
        }
        else if (const FStructProperty* Struct = CastField<FStructProperty>(Prop); Struct && Val->Type == EJson::Object && Val->AsObject().IsValid())
        {
            for (const auto& KV : Val->AsObject()->Values)
            {
                const FString Member = RS::Json::KeyString(KV.Key);
                if (TOptional<FRsRpcError> E = FindPathRefusal(FindPropertyByJsonName(Struct->Struct, Member), KV.Value,
                                                               Key, What + TEXT(".") + Member))
                {
                    return E;
                }
            }
        }
        return {};
    }

    /** The preset lock (testbed 2.1d T5, E3): the config keys a preset owns, refused before anything else is
     *  decided or written. The preset that counts is the EFFECTIVE one: the call's own SensorPreset value
     *  when the call sets it (so a call that clears the preset and sets a field it owned applies), else the
     *  assigned one. A preset value that does not apply is left to the strict pre-pass (-32004): that call
     *  is refused whatever the lock says.
     *  @return The -32012 preset_owned refusal — data.field the first owned key, data.fields every one
     *          ("config.<key>", call order), data.preset the preset's path (what a config names it by) —
     *          or unset when no key of the call is owned. */
    TOptional<FRsRpcError> FindPresetOwnedKeys(UObject* Target, const TSharedPtr<FJsonObject>& Config)
    {
        const ISensorInterface* Sensor = Cast<ISensorInterface>(Target);
        FObjectPropertyBase* PresetProperty = Sensor ? Sensor->GetPresetProperty() : nullptr;
        if (!PresetProperty) { return {}; }

        UObject* Effective = FSensorInterfaceUtils::GetAssignedPreset(Target);
        for (const auto& KV : Config->Values)
        {
            void* Addr = nullptr;
            if (ResolvePropertyPath(Target, RS::Json::KeyString(KV.Key), Addr) == PresetProperty
                && !JsonValueAsObject(PresetProperty, KV.Value, Effective))
            {
                return {};
            }
        }
        if (!Effective) { return {}; }

        const TArray<const FProperty*> Owned = FSensorInterfaceUtils::GetPresetOwnedProperties(Target, Effective);
        TArray<FString> OwnedFields;
        for (const auto& KV : Config->Values)
        {
            const FString Key = RS::Json::KeyString(KV.Key);
            void* Addr = nullptr;
            if (Owned.Contains(ResolvePropertyPath(Target, Key, Addr)))
            {
                OwnedFields.Add(TEXT("config.") + Key);
            }
        }
        if (OwnedFields.Num() == 0) { return {}; }

        FRsRpcError Error(RsErr_PresetOwned,
            FString::Printf(TEXT("'%s' is owned by the preset '%s' (it sets it when the sensor initializes); clear SensorPreset "
                "to set it by hand (in the same call works); nothing was applied"),
                *FString::Join(OwnedFields, TEXT("', '")), *Effective->GetPathName()),
            RsReason::PresetOwned, OwnedFields[0]);
        TArray<TSharedPtr<FJsonValue>> Fields;
        for (const FString& F : OwnedFields) { Fields.Add(MakeShared<FJsonValueString>(F)); }
        Error.Data->SetArrayField(TEXT("fields"), Fields);
        Error.Data->SetStringField(TEXT("preset"), Effective->GetPathName());
        return Error;
    }
}

    /** The first config key that would change which controller or subsystem drives the
     *  sensor, or empty. Reflection writes of CommonSettings.ControlMode / TargetController
     *  bypass SetControlMode, and with it re-registration and its refusal while recording
     *  (a sensor that leaves a running session and comes back misses every event between). */
    FString FindRoutingConfigKey(const TSharedPtr<FJsonObject>& Config)
    {
        if (!Config.IsValid()) { return FString(); }
        for (const auto& KV : Config->Values)
        {
            const FString Key = RS::Json::KeyString(KV.Key);
            if (Key.EndsWith(TEXT("CommonSettings.ControlMode"), ESearchCase::IgnoreCase)
                || Key.EndsWith(TEXT("CommonSettings.TargetController"), ESearchCase::IgnoreCase))
            {
                return Key;
            }
        }
        return FString();
    }

    /** Apply every key/value pair in Config to Target via reflection.
     *  STRICT (testbed 2.1d A2 for attach_sensor, T3c for configure_sensor; RS ADR-0044): every path is
     *  decided before anything is written, and one that would not apply refuses the call whole.
     *  @param OutApplied  The paths applied: every key of Config when the call is not refused.
     *  @param RefusedWhat The opening of a config_path_invalid refusal's message (what the call did).
     *  @return false when the call is REFUSED as a whole (OutRefusal is the RPC error), with NOTHING
     *          written — no property, no shutdown or re-init: it writes a path an RPC caller may not (-32602,
     *          config_key_not_settable for an OutputPath or a file path, param_invalid for a Subfolder that leaves the
     *          sensor's folder: USensorApiSubsystem::RpcPathRule; checked first), or names a field the effective preset owns
     *          (-32012, preset_owned, with `fields` and `preset`; checked next), or gives a session-fixed field a value
     *          outside its range, or one that is not a JSON number (-32602, param_invalid), or names one
     *          of a sensor a running session records (-32011, session_fixed, with `fields`: every
     *          session-fixed key of the call), or has a path that does not apply (-32004,
     *          config_path_invalid, with `fields`: every such path). A field is the key's path in
     *          params: "config.<key>". */
    bool ApplyJsonConfig(UObject* Target, const TSharedPtr<FJsonObject>& Config,
                        int32& OutApplied, const FString& RefusedWhat, FRsRpcError& OutRefusal)
    {
        OutApplied = 0;
        if (!Target || !Config.IsValid()) { return true; }

        const ISensorInterface* Sensor = Cast<ISensorInterface>(Target);

        // UE 5.8 changed FJsonObject's key type from FString to UE::FSharedString. Naming
        // TPair<FString, ...> as the loop element type therefore builds a temporary pair
        // (an extra string copy) every iteration and binds the reference to it — silent
        // under MSVC, fatal under clang's -Wrange-loop-construct + -Werror. Deduce the real
        // element type and convert the key once, whole (RS::Json::KeyString: `*KV.Key` and `Len()`
        // exist on both the old and new key types, so this stays correct on the 5.6/5.7 branches too).
        auto ApplyAll = [&]()
        {
            // Every path here was decided to apply (the strict pre-pass below), against the state the
            // sensor is in now: a session-fixed key has shut it down before this runs.
            for (const auto& KV : Config->Values)
            {
                const FString Key = RS::Json::KeyString(KV.Key);

                void* Addr = nullptr;
                FProperty* Prop = ResolvePropertyPath(Target, Key, Addr);
                if (Prop && Addr && ApplyJsonValueToProperty(Prop, Addr, KV.Value))
                {
                    ++OutApplied;
                }
                else
                {
                    // NOTE: unreachable by construction: JsonValueApplies ran this same conversion on a scratch value.
                    UE_LOG(LogRsApiHandlers, Error,
                        TEXT("config path '%s' passed the strict check and then did not apply (a server bug)"), *Key);
                }
            }
        };

        // A path an RPC caller may not write refuses the whole call first: an output folder (OutputPath), a file
        // (FFilePath / FDirectoryPath), or a Subfolder that leaves the sensor's folder — they went around the output
        // roots (testbed 2.3 step 1 fix round). Test: RealisticSensors.Api.ConfigPaths.RpcRefusals.
        for (const auto& KV : Config->Values)
        {
            const FString Key = RS::Json::KeyString(KV.Key);
            void* Addr = nullptr;
            if (TOptional<FRsRpcError> PathRefusal = FindPathRefusal(ResolvePropertyPath(Target, Key, Addr), KV.Value, Key, Key))
            {
                UE_LOG(LogRsApiHandlers, Warning, TEXT("%s"), *PathRefusal->Message);
                OutRefusal = MoveTemp(*PathRefusal);
                return false;
            }
        }

        // A field the effective preset owns refuses the whole call before anything but a path is decided: the
        // preset would overwrite it at the next init, while the reply counted it as applied. First, so a
        // DVS's ImageWidth (preset-owned AND session-fixed) is refused for the preset, which is the reason
        // a caller can act on. Tests: RealisticSensors.PresetLock.DVSRpcRefused, .LiDARRpcRefused,
        // .ClearThenSet.
        if (TOptional<FRsRpcError> PresetRefusal = FindPresetOwnedKeys(Target, Config))
        {
            UE_LOG(LogRsApiHandlers, Warning, TEXT("%s"), *PresetRefusal->Message);
            OutRefusal = MoveTemp(*PresetRefusal);
            return false;
        }

        // A session-fixed field (ISensorInterface::GetSessionFixedRange) takes the whole call
        // through the one path for it, which refuses it BEFORE anything is written — a value outside
        // its range, or while a running session records the sensor: one such key fails the call and
        // no other key is applied. A value that is not a JSON number is refused here: it could not be
        // range-checked.
        // Tests: RealisticSensors.SessionFixed.ConfigureRefusedMidSession, .OutOfRangeRefused,
        // .CubeFaceResolution.
        TArray<FSessionFixedValue> SessionFixed;
        TArray<FString> SessionFixedFields;   // "config.<key>", beside SessionFixed
        FString OutOfRangeField;              // the first one outside its range, as ChangeSessionFixedField judges it
        USceneComponent* SensorComponent = Cast<USceneComponent>(Target);
        if (Sensor && SensorComponent)
        {
            for (const auto& KV : Config->Values)
            {
                const FString Key = RS::Json::KeyString(KV.Key);
                void* Addr = nullptr;
                const FProperty* Prop = ResolvePropertyPath(Target, Key, Addr);
                const TOptional<FInt32Interval> Range = Sensor->GetSessionFixedRange(Prop);
                if (!Range.IsSet())
                {
                    continue;
                }
                if (!KV.Value.IsValid() || KV.Value->Type != EJson::Number)
                {
                    OutRefusal = FRsRpcError(RsErr_InvalidParams,
                        FString::Printf(TEXT("'%s' takes a JSON number in [%d, %d]; nothing was applied"),
                            *Key, Range->Min, Range->Max),
                        RsReason::ParamInvalid, TEXT("config.") + Key);
                    return false;
                }
                const int64 Value = static_cast<int64>(KV.Value->AsNumber());   // as ApplyJsonValueToProperty writes it
                SessionFixed.Add({ Prop, Value });
                SessionFixedFields.Add(TEXT("config.") + Key);
                if (OutOfRangeField.IsEmpty() && (Value < Range->Min || Value > Range->Max))
                {
                    OutOfRangeField = SessionFixedFields.Last();
                }
            }
        }

        // STRICT: every path is decided BEFORE anything is written, and one that would not apply refuses the
        // call whole — no property is written, and no session-fixed key shuts the sensor down or re-inits it.
        // A setting left as it was while the caller believes it changed renders plausible output as if
        // configured as asked (mind: a silent substitution decodes garbage as data), and a `skipped` list in
        // a success reply only helped a caller that read it. The session-fixed refusals come first (they
        // write nothing either, and they are what such a call got before this check): a value out of range,
        // or a sensor a running session records, is refused by ChangeSessionFixedField below.
        // NOTE: an array is replaced only while the sensor is NOT initialized when it is written — in
        // attach_sensor's config, or by configure_sensor before the first session. What a sensor builds from
        // its arrays it builds at init: a DVS output added mid-session wrote nothing, because the buffer it
        // needs was sized then. A call with a session-fixed key (that is not refused) writes after the
        // sensor is shut down, so its arrays apply. Tests: RealisticSensors.Api.ConfigArrayRules,
        // .ConfigSetsWholeArrays, .AttachSensorRefusesAPathThatDoesNotApply,
        // RealisticSensors.SessionFixed.RefusedConfigureLeavesTheSensor.
        FString RecordedBy;
        const bool bSessionFixedRefuses = SessionFixed.Num() > 0
            && (!OutOfRangeField.IsEmpty() || FSensorInterfaceUtils::IsInRunningSession(SensorComponent, RecordedBy));
        if (!bSessionFixedRefuses)
        {
            const bool bInitializedAtWrite = SessionFixed.Num() == 0 && Sensor && Sensor->IsInitialized();
            TArray<FString> Invalid;
            for (const auto& KV : Config->Values)
            {
                const FString Key = RS::Json::KeyString(KV.Key);
                void* Addr = nullptr;
                FProperty* Prop = ResolvePropertyPath(Target, Key, Addr);
                if (!Prop || !Addr || (bInitializedAtWrite && CastField<FArrayProperty>(Prop)) || !JsonValueApplies(Prop, KV.Value))
                {
                    Invalid.Add(RS::Json::KeyForMessage(Key));   // a NUL named as the \u0000 it was sent as
                }
            }
            if (Invalid.Num() > 0)
            {
                OutRefusal = ConfigPathInvalid(Invalid, RefusedWhat);
                return false;
            }
        }

        if (SessionFixed.Num() == 0)
        {
            ApplyAll();
            // A started LiDAR whose LabelConfig was written follows its labels switch now: it joins or leaves the world's
            // label readers, and a refused join is asked again. A write of any other key asks the world nothing, so it
            // repeats no refusal (RS ADR-0051).
            if (ULiDARSensor* Lidar = Cast<ULiDARSensor>(Target))
            {
                for (const auto& KV : Config->Values)
                {
                    TArray<FString> Segments;
                    RS::Json::KeyString(KV.Key).ParseIntoArray(Segments, TEXT("."), /*CullEmpty*/ true);
                    if (Segments.Num() > 0 && FName(*Segments[0]) == GET_MEMBER_NAME_CHECKED(ULiDARSensor, LabelConfig))
                    {
                        Lidar->FollowLabelSwitch();
                        break;
                    }
                }
            }
            return true;
        }
        FString Refusal;
        switch (FSensorInterfaceUtils::ChangeSessionFixedField(SensorComponent, SessionFixed, ApplyAll, Refusal))
        {
            case ESessionFixedChange::Applied:
                return true;
            case ESessionFixedChange::OutOfRange:
                OutRefusal = FRsRpcError(RsErr_InvalidParams, Refusal, RsReason::ParamInvalid, OutOfRangeField);
                return false;
            case ESessionFixedChange::InRunningSession:
            {
                // 2.1c D2: data {reason: "session_fixed", field}; `fields` names every key refused.
                OutRefusal = FRsRpcError(RsErr_SessionFixed, Refusal, RsReason::SessionFixed, SessionFixedFields[0]);
                TArray<TSharedPtr<FJsonValue>> Fields;
                for (const FString& F : SessionFixedFields) { Fields.Add(MakeShared<FJsonValueString>(F)); }
                OutRefusal.Data->SetArrayField(TEXT("fields"), Fields);
                return false;
            }
        }
        return true;
    }
}
