// SensorApiReplySchemaTests.cpp — the RPC server checks its own replies against the schema it
// loaded (testbed 2.1d D2, B3; ADR-0044): a success reply against its method's `returns`, an error's
// `data` against definitions.error_data. In an editor build — the editor, `UnrealEditor.exe -game` as
// the stage runner launches it, UnrealEditor-Cmd automation — a mismatch replaces the reply with
// -32603 data {reason: "reply_schema", field} and logs an Error naming the method and the field.
//
//   Api.Schema.Reply.MismatchRefused   a wrong-typed member, a missing required member, a member a CLOSED
//                                      (additionalProperties: false) object does not declare, an error whose
//                                      data is the wrong shape: each refused with -32603 reply_schema,
//                                      on the /rpc route and through InvokeMethod alike, with its field;
//                                      a reply that matches goes out unchanged, an undescribed member of an
//                                      OPEN object included
//   Api.Schema.Reply.NonFiniteIsNull   a reply number that is NaN, +inf or -inf goes out as `null` (testbed
//                                      2.1i, the owner's decision 2026-11-01; it went out as bare `nan`/`inf`,
//                                      which Python's json rejects, so the whole reply was unreadable); every
//                                      finite number and the layout are the engine's, byte for byte
//   Api.Schema.Reply.SolveReportsHeld  solve_thermal_steady_state and thermal_diurnal_spinup replies carry
//                                      `held`, the count of values held at their last finite value
//                                      (review fix, 2026-11-01), so a client need not guess the cause
//   Api.Schema.Reply.NonFiniteRealSchema
//                                      the same, against the REAL schema (review fix, 2026-11-01): the reply
//                                      check treats a reply's non-finite number as the null it is written as,
//                                      so get_thermal_inputs (number-or-null on its inputs and outputs) replies
//                                      with null for a bad input, while a NaN anywhere else (get_thermal_levels
//                                      t_c) is still -32603 reply_schema in an editor build; a non-finite PARAM
//                                      is still -32602
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Api.Schema.Reply;Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/ThermalLevelRegistry.h"
#include "Api/SensorApiSubsystem.h"
#include "Dom/JsonObject.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** Five probe methods — four with one `returns` schema, one with a closed one — and the error_data
     *  shape the reply check holds an error's data to. */
    const TCHAR* const ReplySchemaMethods = TEXT(R"(
        "good":      {"params": {"type": "object", "additionalProperties": false}, "returns": {"$ref": "#/definitions/reply"}},
        "wrong":     {"params": {"type": "object", "additionalProperties": false}, "returns": {"$ref": "#/definitions/reply"}},
        "missing":   {"params": {"type": "object", "additionalProperties": false}, "returns": {"$ref": "#/definitions/reply"}},
        "bad_data":  {"params": {"type": "object", "additionalProperties": false}, "returns": {"$ref": "#/definitions/reply"}},
        "closed":    {"params": {"type": "object", "additionalProperties": false}, "returns": {"$ref": "#/definitions/closed_reply"}}
    )");
    const TCHAR* const ReplySchemaDefinitions = TEXT(R"(
        "reply": {"type": "object", "required": ["n", "items"], "properties": {
            "n": {"type": "integer", "minimum": 0},
            "items": {"type": "array", "items": {"type": "string"}}}},
        "closed_reply": {"type": "object", "additionalProperties": false, "properties": {
            "n": {"type": "integer"}}},
        "error_data": {"type": "object", "required": ["reason"], "properties": {
            "reason": {"type": "string"}, "field": {"type": "string"}}}
    )");

    TSharedPtr<FJsonObject> Reply(double N, const TCHAR* Item)
    {
        TSharedPtr<FJsonObject> R = MakeShared<FJsonObject>();
        R->SetNumberField(TEXT("n"), N);
        R->SetArrayField(TEXT("items"), { MakeShared<FJsonValueString>(Item) });
        return R;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiReplyMismatchRefusedTest,
    "RealisticSensors.Api.Schema.Reply.MismatchRefused",
    TestFlags)
bool FRsApiReplyMismatchRefusedTest::RunTest(const FString& Parameters)
{
    using namespace RealisticSensorsTests;
    USensorApiSubsystem* Sub = NewObject<USensorApiSubsystem>(GetTransientPackage());
    // A matching reply, with a member its OPEN `returns` object does not describe: that passes.
    Sub->RegisterMethod(TEXT("good"), [](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        TSharedPtr<FJsonObject> R = Reply(3, TEXT("a"));
        R->SetStringField(TEXT("extra"), TEXT("undescribed"));
        return R;
    });
    // A member of the wrong type: an item that is a number where the schema says string.
    Sub->RegisterMethod(TEXT("wrong"), [](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        TSharedPtr<FJsonObject> R = Reply(3, TEXT("a"));
        R->SetArrayField(TEXT("items"), { MakeShared<FJsonValueString>(TEXT("a")), MakeShared<FJsonValueNumber>(7) });
        return R;
    });
    // A required member left out.
    Sub->RegisterMethod(TEXT("missing"), [](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        TSharedPtr<FJsonObject> R = Reply(3, TEXT("a"));
        R->RemoveField(TEXT("n"));
        return R;
    });
    // A member the closed `returns` object does not declare (testbed 2.1d T3a: as capture's sensors[] items,
    // folder_refusal and actor_names_report are closed); "good" carries the same kind of member and passes.
    Sub->RegisterMethod(TEXT("closed"), [](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        TSharedPtr<FJsonObject> R = MakeShared<FJsonObject>();
        R->SetNumberField(TEXT("n"), 3);
        R->SetStringField(TEXT("extra"), TEXT("undeclared"));
        return R;
    });
    // An error whose data.field is not a string.
    Sub->RegisterMethod(TEXT("bad_data"), [](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        FRsRpcError E(-32001, TEXT("no such actor"), TEXT("actor_not_found"));
        E.Data->SetNumberField(TEXT("field"), 5);
        return E;
    });
    if (!TestTrue(TEXT("the probe schema loads"), Sub->LoadSchema(WriteTestSchemaFile(TEXT("reply.schema.json"), FString::Printf(
        TEXT("{\"version\": \"%s\", \"definitions\": {%s}, \"methods\": {%s}}"),
        USensorApiSubsystem::SchemaVersion, ReplySchemaDefinitions, ReplySchemaMethods)))))
    {
        return false;
    }

    auto Post = [&](const TCHAR* Method)
    {
        return PostRpc(Sub, FString::Printf(TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "%s"})"), Method));
    };

    // A reply that matches goes out as the handler made it, the member its open object does not describe included.
    {
        const FRpcReply R = Post(TEXT("good"));
        const TSharedPtr<FJsonObject>* Result = nullptr;
        TestTrue(FString::Printf(TEXT("good: a success reply (error %d %s)"), R.ErrorCode(), *R.ErrorMessage()),
            R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result) && (*Result)->GetNumberField(TEXT("n")) == 3.0
            && (*Result)->GetStringField(TEXT("extra")) == TEXT("undescribed"));
    }

    struct FCase { const TCHAR* Method; const TCHAR* Field; };
    const FCase Cases[] = {
        { TEXT("wrong"),    TEXT("result.items[1]") },
        { TEXT("missing"),  TEXT("result.n") },
        { TEXT("closed"),   TEXT("result.extra") },
        { TEXT("bad_data"), TEXT("error.data.field") },
    };
#if WITH_EDITOR
    // Each mismatch is said once per call, at Error, naming the method and the field: twice per case
    // below (the /rpc route, then InvokeMethod).
    for (const FCase& C : Cases)
    {
        AddExpectedErrorPlain(FString::Printf(TEXT("%s: the reply does not match the schema at '%s'"), C.Method, C.Field),
            EAutomationExpectedErrorFlags::Contains, 2);
    }
    for (const FCase& C : Cases)
    {
        const FRpcReply R = Post(C.Method);
        TestFalse(FString::Printf(TEXT("%s: no result"), C.Method), R.Body.IsValid() && R.Body->HasField(TEXT("result")));
        TestEqual(FString::Printf(TEXT("%s: -32603 (%s)"), C.Method, *R.ErrorMessage()), R.ErrorCode(), -32603);
        TestEqual(FString::Printf(TEXT("%s: data.reason"), C.Method), R.ErrorDataString(TEXT("reason")), FString(TEXT("reply_schema")));
        TestEqual(FString::Printf(TEXT("%s: data.field is the path in the reply"), C.Method), R.ErrorDataString(TEXT("field")), FString(C.Field));
        TestTrue(FString::Printf(TEXT("%s: the message names the method ('%s')"), C.Method, *R.ErrorMessage()),
            R.ErrorMessage().StartsWith(FString(C.Method) + TEXT(":")));

        int32 Code = 0;
        FString Msg;
        TestFalse(FString::Printf(TEXT("%s via InvokeMethod: no result"), C.Method), Sub->InvokeMethod(C.Method, nullptr, Code, Msg).IsValid());
        TestEqual(FString::Printf(TEXT("%s via InvokeMethod: -32603 (%s)"), C.Method, *Msg), Code, -32603);
    }
#else
    // NOTE: a non-editor, non-shipping build logs the mismatch and sends the reply unchanged (ADR-0044):
    // a missing line in the schema must not break a call that works.
    for (const FCase& C : Cases)
    {
        AddExpectedErrorPlain(FString::Printf(TEXT("%s: the reply does not match the schema at '%s'"), C.Method, C.Field),
            EAutomationExpectedErrorFlags::Contains, 1);
        const FRpcReply R = Post(C.Method);
        TestNotEqual(FString::Printf(TEXT("%s: sent unchanged, not -32603"), C.Method), R.ErrorCode(), -32603);
    }
#endif
    return true;
}

namespace
{
    /** The first bare word outside a string literal that JSON does not have (anything but true, false
     *  and null), or empty. `nan` and `inf` are what the engine's `%g` writes for a non-finite number;
     *  Python's json rejects them, while the ENGINE's reader takes them (measured: it parsed them), so
     *  a parse by the engine proves nothing about a client. */
    FString FirstNonJsonWord(const FString& Text)
    {
        bool bInString = false;
        for (int32 i = 0; i < Text.Len(); ++i)
        {
            const TCHAR C = Text[i];
            if (bInString)
            {
                if (C == TEXT('\\')) { ++i; }
                else if (C == TEXT('"')) { bInString = false; }
                continue;
            }
            if (C == TEXT('"')) { bInString = true; continue; }
            if (FChar::IsAlpha(C))
            {
                int32 j = i;
                while (j < Text.Len() && FChar::IsAlpha(Text[j])) { ++j; }
                const FString Word = Text.Mid(i, j - i);
                // An exponent (1e+300) is a letter inside a number: skip it with the number.
                const bool bExponent = (Word == TEXT("e") || Word == TEXT("E")) && i > 0 && FChar::IsDigit(Text[i - 1]);
                if (!bExponent && Word != TEXT("true") && Word != TEXT("false") && Word != TEXT("null")) { return Word; }
                i = j - 1;
            }
        }
        return FString();
    }

    /** Read JSON text and say whether it holds what a non-finite-is-null writer must produce: no word
     *  a client's parser refuses (FirstNonJsonWord), and, read back and re-written by the ENGINE's own
     *  writer — the stock print policy, the same layout — the same text byte for byte, so every finite
     *  number and all the layout are exactly what the engine writes. */
    bool ParsesAndMatchesEngineText(FAutomationTestBase& Test, const TCHAR* What, const FString& Text, bool bCondensed,
                                    TSharedPtr<FJsonObject>& OutObject)
    {
        const FString Bad = FirstNonJsonWord(Text);
        Test.TestTrue(FString::Printf(TEXT("%s: no word outside a string that JSON does not have (found '%s')"), What, *Bad),
                      Bad.IsEmpty());
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
        if (!Test.TestTrue(FString::Printf(TEXT("%s: the text parses:\n%s"), What, *Text),
                           FJsonSerializer::Deserialize(Reader, OutObject) && OutObject.IsValid()))
        {
            return false;
        }
        FString Engine;
        if (bCondensed)
        {
            const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> W =
                TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Engine);
            FJsonSerializer::Serialize(OutObject.ToSharedRef(), W);
        }
        else
        {
            const TSharedRef<TJsonWriter<>> W = TJsonWriterFactory<>::Create(&Engine);
            FJsonSerializer::Serialize(OutObject.ToSharedRef(), W);
        }
        return Test.TestEqual(FString::Printf(TEXT("%s: byte for byte the engine's text for the same values"), What), Text, Engine);
    }

    /** The member is JSON null. */
    bool IsNullField(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key)
    {
        const TSharedPtr<FJsonValue> V = Obj.IsValid() ? Obj->TryGetField(Key) : nullptr;
        return V.IsValid() && V->IsNull();
    }
}

// RED (2026-11-01, before RS::Json::Serialize): the reply text carried `"t_c": nan` and did not parse.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiReplyNonFiniteIsNullTest,
    "RealisticSensors.Api.Schema.Reply.NonFiniteIsNull",
    TestFlags)
bool FRsApiReplyNonFiniteIsNullTest::RunTest(const FString& Parameters)
{
    using namespace RealisticSensorsTests;
    USensorApiSubsystem* Sub = NewObject<USensorApiSubsystem>(GetTransientPackage());
    Sub->RegisterMethod(TEXT("numbers"), [](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        TSharedPtr<FJsonObject> R = MakeShared<FJsonObject>();
        R->SetNumberField(TEXT("t_c"), std::numeric_limits<double>::quiet_NaN());
        R->SetNumberField(TEXT("plus_inf"), std::numeric_limits<double>::infinity());
        R->SetNumberField(TEXT("minus_inf"), -std::numeric_limits<double>::infinity());
        R->SetNumberField(TEXT("tenth"), 0.1);
        R->SetNumberField(TEXT("big"), 1.0e300);
        R->SetNumberField(TEXT("float_value"), (double)29.5265465f);
        R->SetNumberField(TEXT("count"), 3);
        R->SetArrayField(TEXT("mixed"), { MakeShared<FJsonValueNumber>(std::numeric_limits<double>::quiet_NaN()),
                                          MakeShared<FJsonValueNumber>(1.5) });
        TSharedPtr<FJsonObject> Inner = MakeShared<FJsonObject>();
        Inner->SetNumberField(TEXT("t_deep_c"), std::numeric_limits<double>::infinity());
        Inner->SetStringField(TEXT("name"), TEXT("Stone"));
        R->SetObjectField(TEXT("level"), Inner);
        return R;
    });
    if (!TestTrue(TEXT("the probe schema loads"), LoadTestSchema(Sub,
        TEXT(R"("numbers": {"params": {"type": "object", "additionalProperties": false}, "returns": {"type": "object"}})"))))
    {
        return false;
    }

    // The reply's TEXT, as the client receives it (PostRpc parses it, and the point is the text).
    FString Text;
    {
        FHttpServerRequest Request;
        Request.Headers = ClientHeaders();
        const FTCHARToUTF8 Utf8(TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "numbers"})"));
        Request.Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
        Sub->HandleRpcRequest(Request, [&Text](TUniquePtr<FHttpServerResponse>&& Response)
        {
            Text = USensorApiSubsystem::DecodeRequestBody(Response->Body);
        });
    }

    TSharedPtr<FJsonObject> Body;
    if (!ParsesAndMatchesEngineText(*this, TEXT("the /rpc reply"), Text, /*bCondensed*/ false, Body)) { return false; }
    const TSharedPtr<FJsonObject>* Result = nullptr;
    if (!TestTrue(TEXT("a success reply"), Body->TryGetObjectField(TEXT("result"), Result))) { return false; }
    TestTrue(TEXT("NaN is null"), IsNullField(*Result, TEXT("t_c")));
    TestTrue(TEXT("+inf is null"), IsNullField(*Result, TEXT("plus_inf")));
    TestTrue(TEXT("-inf is null"), IsNullField(*Result, TEXT("minus_inf")));
    TestEqual(TEXT("0.1 reads back exactly"), (*Result)->GetNumberField(TEXT("tenth")), 0.1);
    TestEqual(TEXT("1e300 reads back exactly"), (*Result)->GetNumberField(TEXT("big")), 1.0e300);
    TestEqual(TEXT("a float reads back exactly"), (*Result)->GetNumberField(TEXT("float_value")), (double)29.5265465f);
    TestEqual(TEXT("an integer reads back exactly"), (*Result)->GetNumberField(TEXT("count")), 3.0);
    const TArray<TSharedPtr<FJsonValue>>* Mixed = nullptr;
    TestTrue(TEXT("an array element: NaN is null, 1.5 stays"),
        (*Result)->TryGetArrayField(TEXT("mixed"), Mixed) && Mixed->Num() == 2 && (*Mixed)[0]->IsNull()
        && (*Mixed)[1]->AsNumber() == 1.5);
    const TSharedPtr<FJsonObject>* Level = nullptr;
    TestTrue(TEXT("a nested member: inf is null"),
        (*Result)->TryGetObjectField(TEXT("level"), Level) && IsNullField(*Level, TEXT("t_deep_c")));
    TestTrue(TEXT("\"t_c\": null in the text, a space after the colon as for any number"), Text.Contains(TEXT("\"t_c\": null")));
    return true;
}

// RED (2026-11-01, fea91de9): get_thermal_inputs with a NaN input was -32603 reply_schema
// ("... must be a finite number"): the reply check refused the NaN before it could be written as null.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiReplyNonFiniteRealSchemaTest,
    "RealisticSensors.Api.Schema.Reply.NonFiniteRealSchema",
    TestFlags)
bool FRsApiReplyNonFiniteRealSchemaTest::RunTest(const FString& Parameters)
{
    using namespace RealisticSensorsTests;
    FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    UThermalWorldSubsystem* TWS = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("the API subsystem (real schema)"), Api) || !TestNotNull(TEXT("the thermal subsystem"), TWS)) { return false; }

    // 1. get_thermal_inputs reports a bad input: number-or-null there, so null goes out.
    FThermalLevelKey KI;
    KI.Scope = EThermalLevelScope::Type;
    KI.Name  = FName(TEXT("PoisonInputs"));
    TWS->GetOrCreateLevel(KI).Mat.BulkTempOffset_C = std::numeric_limits<float>::quiet_NaN();
    {
        const FRpcReply R = PostRpc(Api, TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "get_thermal_inputs", "params": {"scope": "type", "name": "PoisonInputs"}})"));
        const TSharedPtr<FJsonObject>* Result = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* Levels = nullptr;
        if (TestTrue(FString::Printf(TEXT("get_thermal_inputs with a NaN input: a success reply (error %d %s)"), R.ErrorCode(), *R.ErrorMessage()),
                     R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)
                     && (*Result)->TryGetArrayField(TEXT("levels"), Levels) && Levels->Num() == 1))
        {
            const TSharedPtr<FJsonObject> Entry = (*Levels)[0]->AsObject();
            const TSharedPtr<FJsonObject>* In = nullptr;
            const TSharedPtr<FJsonObject>* Out = nullptr;
            TestTrue(TEXT("inputs.bulk_temp_offset_c is null"),
                     Entry->TryGetObjectField(TEXT("inputs"), In) && IsNullField(*In, TEXT("bulk_temp_offset_c")));
            TestTrue(TEXT("outputs.t_eq_c is null"),
                     Entry->TryGetObjectField(TEXT("outputs"), Out) && IsNullField(*Out, TEXT("t_eq_c")));
            TestTrue(TEXT("a finite input stays a number"),
                     In && (*In)->HasTypedField<EJson::Number>(TEXT("air_c")));
        }
    }

    // 1b. A bad ENVIRONMENT input has a provenance copy (provenance.air_c beside inputs.air_c): number-or-null
    //     too, so the reply still goes out (review fix, 2026-11-01; red on 885b16c0: -32603 reply_schema at
    //     'result.levels[0].provenance.air_c').
    {
        UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(Fx.World);
        Profile->AirTemperatureMean_C     = std::numeric_limits<float>::quiet_NaN();
        UThermalClimateProfile* Was = TWS->DefaultClimateProfile;
        TWS->DefaultClimateProfile = Profile;
        TWS->GetOrCreateLevel(KI).Mat.BulkTempOffset_C = 0.0f;
        const FRpcReply R = PostRpc(Api, TEXT(R"({"jsonrpc": "2.0", "id": 4, "method": "get_thermal_inputs", "params": {"scope": "type", "name": "PoisonInputs"}})"));
        const TSharedPtr<FJsonObject>* Result = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* Levels = nullptr;
        if (TestTrue(FString::Printf(TEXT("get_thermal_inputs with a NaN air temperature: a success reply (error %d %s)"), R.ErrorCode(), *R.ErrorMessage()),
                     R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)
                     && (*Result)->TryGetArrayField(TEXT("levels"), Levels) && Levels->Num() == 1))
        {
            const TSharedPtr<FJsonObject> Entry = (*Levels)[0]->AsObject();
            const TSharedPtr<FJsonObject>* In = nullptr;
            const TSharedPtr<FJsonObject>* Prov = nullptr;
            TestTrue(TEXT("inputs.air_c is null"), Entry->TryGetObjectField(TEXT("inputs"), In) && IsNullField(*In, TEXT("air_c")));
            TestTrue(TEXT("provenance.air_c is null"), Entry->TryGetObjectField(TEXT("provenance"), Prov) && IsNullField(*Prov, TEXT("air_c")));
        }
        TWS->DefaultClimateProfile = Was;
    }

    // 2. A NaN where the schema says number (get_thermal_levels t_c): still a loud reply_schema in an editor build.
    FThermalLevelKey KL;
    KL.Scope = EThermalLevelScope::Type;
    KL.Name  = FName(TEXT("NaNLevel"));
    TWS->GetOrCreateLevel(KL).T_C = std::numeric_limits<float>::quiet_NaN();
#if WITH_EDITOR
    AddExpectedErrorPlain(TEXT("get_thermal_levels: the reply does not match the schema at 'result.levels["),
        EAutomationExpectedErrorFlags::Contains, 1);
    {
        const FRpcReply R = PostRpc(Api, TEXT(R"({"jsonrpc": "2.0", "id": 2, "method": "get_thermal_levels"})"));
        TestEqual(FString::Printf(TEXT("get_thermal_levels with a NaN t_c: -32603 (%s)"), *R.ErrorMessage()), R.ErrorCode(), -32603);
        TestEqual(TEXT("...data.reason reply_schema"), R.ErrorDataString(TEXT("reason")), FString(TEXT("reply_schema")));
        TestTrue(FString::Printf(TEXT("...data.field names t_c (%s)"), *R.ErrorDataString(TEXT("field"))),
                 R.ErrorDataString(TEXT("field")).EndsWith(TEXT(".t_c")));
    }
#endif

    // 3. A non-finite PARAM is still refused (UE reads 1e999 as an infinity).
    {
        const FRpcReply R = PostRpc(Api, TEXT(R"({"jsonrpc": "2.0", "id": 3, "method": "pin_thermal_level", "params": {"scope": "type", "name": "Stone", "temp_c": 1e999}})"));
        TestEqual(FString::Printf(TEXT("pin_thermal_level temp_c 1e999: -32602 (%s)"), *R.ErrorMessage()), R.ErrorCode(), -32602);
        TestEqual(TEXT("...data.reason param_invalid"), R.ErrorDataString(TEXT("reason")), FString(TEXT("param_invalid")));
    }
    return true;
}

// RED (2026-11-01, 16bed306): "the solve reply carries held" — the reply had no `held`.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiReplySolveReportsHeldTest,
    "RealisticSensors.Api.Schema.Reply.SolveReportsHeld",
    TestFlags)
bool FRsApiReplySolveReportsHeldTest::RunTest(const FString& Parameters)
{
    using namespace RealisticSensorsTests;
    FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    UThermalWorldSubsystem* TWS = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("the API subsystem (real schema)"), Api) || !TestNotNull(TEXT("the thermal subsystem"), TWS)) { return false; }

    // One level with a NaN authored offset: its ground seed and its surface are held.
    FThermalLevelKey K;
    K.Scope = EThermalLevelScope::Type;
    K.Name  = FName(TEXT("HeldOnTheWire"));
    FMaterialThermal Mat;
    Mat.BulkTempOffset_C = std::numeric_limits<float>::quiet_NaN();
    TWS->RegisterLevel(K, Mat, FVector::ZeroVector);
    // One Error per value for the whole test: the latches hold across the solve and the spin-up.
    AddExpectedMessagePlain(TEXT("name=HeldOnTheWire, class=0) T_deep_C is not finite"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("name=HeldOnTheWire, class=0) T_C is not finite"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 1);

    auto HeldOf = [this](const FRpcReply& R, const TCHAR* What, double& OutHeld, bool& OutConverged) -> bool
    {
        const TSharedPtr<FJsonObject>* Result = nullptr;
        if (!TestTrue(FString::Printf(TEXT("%s: a success reply (error %d %s)"), What, R.ErrorCode(), *R.ErrorMessage()),
                      R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)))
        {
            return false;
        }
        OutConverged = (*Result)->GetBoolField(TEXT("converged"));
        return TestTrue(FString::Printf(TEXT("%s: the reply carries held"), What), (*Result)->TryGetNumberField(TEXT("held"), OutHeld));
    };
    double Held = -1.0;
    bool bConverged = true;
    if (HeldOf(PostRpc(Api, TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "solve_thermal_steady_state", "params": {"max_iterations": 10, "internal_step_s": 60}})")),
               TEXT("the solve"), Held, bConverged))
    {
        TestEqual(TEXT("the solve: held 1 (one level, counted once)"), Held, 1.0);
        TestFalse(TEXT("the solve: not converged"), bConverged);
    }
    Held = -1.0;
    bConverged = true;
    if (HeldOf(PostRpc(Api, TEXT(R"({"jsonrpc": "2.0", "id": 2, "method": "thermal_diurnal_spinup", "params": {"target_hour": 13.0, "from_hour": 12.0, "internal_step_s": 600}})")),
               TEXT("the spin-up"), Held, bConverged))
    {
        TestEqual(TEXT("the spin-up: held 1"), Held, 1.0);
        TestFalse(TEXT("the spin-up: not converged"), bConverged);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
