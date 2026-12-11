// TestRpcHelpers.h — one /rpc request through the REAL HTTP route handler
// (USensorApiSubsystem::HandleRpcRequest), and the reply as a client reads it: the HTTP status,
// the JSON-RPC body, and the error's code, message and `data` object. For tests that fence what
// goes out on the wire, which InvokeMethod (the dispatch alone) does not show.
#pragma once

#include "CoreMinimal.h"
#include "Api/SensorApiSubsystem.h"
#include "Dom/JsonObject.h"
#include "HttpResultCallback.h"
#include "HttpServerRequest.h"
#include "HttpServerResponse.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace RealisticSensorsTests
{
    /** One /rpc request through USensorApiSubsystem::HandleRpcRequest: the HTTP status and the
     *  parsed body (invalid when the reply had none). */
    struct FRpcReply
    {
        EHttpServerResponseCodes Status = EHttpServerResponseCodes::Unknown;
        TSharedPtr<FJsonObject> Body;

        /** The body's `error` object, or null. */
        TSharedPtr<FJsonObject> Error() const
        {
            const TSharedPtr<FJsonObject>* Err = nullptr;
            return (Body.IsValid() && Body->TryGetObjectField(TEXT("error"), Err)) ? *Err : nullptr;
        }
        int32 ErrorCode() const
        {
            double C = 0.0;
            const TSharedPtr<FJsonObject> Err = Error();
            return (Err.IsValid() && Err->TryGetNumberField(TEXT("code"), C)) ? static_cast<int32>(C) : 0;
        }
        FString ErrorMessage() const
        {
            FString M;
            if (const TSharedPtr<FJsonObject> Err = Error()) { Err->TryGetStringField(TEXT("message"), M); }
            return M;
        }
        /** The error's `data` object, or null. */
        TSharedPtr<FJsonObject> ErrorData() const
        {
            const TSharedPtr<FJsonObject>* Data = nullptr;
            const TSharedPtr<FJsonObject> Err = Error();
            return (Err.IsValid() && Err->TryGetObjectField(TEXT("data"), Data)) ? *Data : nullptr;
        }
        /** A string member of the error's `data`, or "<absent>". */
        FString ErrorDataString(const TCHAR* Key) const
        {
            FString S = TEXT("<absent>");
            if (const TSharedPtr<FJsonObject> Data = ErrorData()) { Data->TryGetStringField(Key, S); }
            return S;
        }
    };

    using FRpcHeaders = TMap<FString, TArray<FString>>;

    /** What rs_client sends (rs_client/core.py): a JSON content type and no Origin. */
    inline FRpcHeaders ClientHeaders()
    {
        FRpcHeaders H;
        H.Add(TEXT("Content-Type"), { TEXT("application/json") });
        return H;
    }

    /** Write a schema file under the automation transient dir and return its path.
     *  @param Name  The file name.
     *  @param Text  Its contents. */
    inline FString WriteTestSchemaFile(const FString& Name, const FString& Text)
    {
        const FString Path = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("RsSchemaTests"), Name);
        FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        return Path;
    }

    /** Give a hand-built subsystem (NewObject, no Initialize) a schema declaring `MethodsJson` — the
     *  body of the schema's "methods" object — at this build's SchemaVersion, as the dispatcher
     *  needs one for every method it dispatches. For tests that register their own probe methods.
     *  @return True when it loaded. */
    inline bool LoadTestSchema(USensorApiSubsystem* Sub, const FString& MethodsJson)
    {
        return Sub->LoadSchema(WriteTestSchemaFile(TEXT("probe.schema.json"), FString::Printf(
            TEXT("{\"version\": \"%s\", \"methods\": {%s}}"), USensorApiSubsystem::SchemaVersion, *MethodsJson)));
    }

    inline FRpcReply PostRpc(USensorApiSubsystem* Sub, const FString& Json, const FRpcHeaders& Headers = ClientHeaders())
    {
        FHttpServerRequest Request;
        Request.Headers = Headers;
        FTCHARToUTF8 Utf8(*Json);
        Request.Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
        FRpcReply Reply;
        Sub->HandleRpcRequest(Request, [&Reply](TUniquePtr<FHttpServerResponse>&& Response)
        {
            Reply.Status = Response->Code;
            if (Response->Body.Num() > 0)
            {
                const FString Text = USensorApiSubsystem::DecodeRequestBody(Response->Body);
                TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
                FJsonSerializer::Deserialize(Reader, Reply.Body);
            }
        });
        return Reply;
    }
}
