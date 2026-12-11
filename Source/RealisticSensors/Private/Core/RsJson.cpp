// RsJson.cpp — RS::Json::Serialize: the engine's JSON writer with non-finite numbers written as
// `null`. See the NOTE in RsJson.h for why every RS writer goes through it.
#include "Core/RsJson.h"

#include "Dom/JsonObject.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Policies/PrettyJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
    /** An engine print policy with its number writers guarded: TJsonWriter writes every number
     *  through `PrintPolicy::WriteFloat` / `WriteDouble` (JsonWriter.h, WriteValueOnly), AFTER the
     *  comma, the identifier and the space, so `null` lands exactly where the number would have.
     *  A finite number goes to the base policy unchanged, so its text is the engine's. The other
     *  number paths are not guarded and need not be: an integer is written through WriteToString
     *  (int64 / uint64, which cannot be non-finite), and a number string (FJsonValueNumberString,
     *  PreferStringRepresentation) through WriteRawJSONValue — RS writes none of those from a float. */
    template <class BasePolicy>
    struct TRsFiniteNumberPolicy : public BasePolicy
    {
        static inline void WriteFloat(FArchive* Stream, float Value)
        {
            if (!FMath::IsFinite(Value)) { BasePolicy::WriteString(Stream, TEXTVIEW("null")); return; }
            BasePolicy::WriteFloat(Stream, Value);
        }

        static inline void WriteDouble(FArchive* Stream, double Value)
        {
            if (!FMath::IsFinite(Value)) { BasePolicy::WriteString(Stream, TEXTVIEW("null")); return; }
            BasePolicy::WriteDouble(Stream, Value);
        }
    };

    template <class BasePolicy>
    FString SerializeWith(const TSharedRef<FJsonObject>& Object)
    {
        using FPolicy = TRsFiniteNumberPolicy<BasePolicy>;
        FString Out;
        const TSharedRef<TJsonWriter<TCHAR, FPolicy>> Writer = TJsonWriterFactory<TCHAR, FPolicy>::Create(&Out);
        FJsonSerializer::Serialize(Object, Writer);
        return Out;
    }
}

FString RS::Json::Serialize(const TSharedRef<FJsonObject>& Object, EStyle Style)
{
    return (Style == EStyle::Condensed)
        ? SerializeWith<TCondensedJsonPrintPolicy<TCHAR>>(Object)
        : SerializeWith<TPrettyJsonPrintPolicy<TCHAR>>(Object);
}

FString RS::Json::KeyForMessage(const FString& Key)
{
    FString Out;
    Out.Reserve(Key.Len());
    for (int32 i = 0; i < Key.Len(); ++i)
    {
        if (Key[i] == 0) { Out += TEXT("\\u0000"); } else { Out.AppendChar(Key[i]); }
    }
    return Out;
}
