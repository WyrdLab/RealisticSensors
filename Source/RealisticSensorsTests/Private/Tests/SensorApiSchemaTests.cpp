// SensorApiSchemaTests.cpp — the RPC server checks every call's params against
// Schema/rs_api.schema.json before the handler runs (testbed 2.1d D1, B1, B2).
//
//   Api.Schema.Checker.EachKeywordRefuses   one red case per keyword the checker implements (type,
//                                           properties, required, $ref, additionalProperties, items,
//                                           enum, minimum, maximum, exclusiveMinimum, minLength,
//                                           minItems, maxItems, oneOf), each with its reason and field;
//                                           a value AT a bound passes; a key holding a NUL is unknown, not
//                                           the key before the NUL
//   Api.Schema.Checker.CaseAndFinite        names and string enum values match ignoring case; the
//                                           field is the schema's spelling; a non-finite number fails
//   Api.Schema.Load.RefusesWhatItCannotCheck  an unimplemented keyword (or shape) — at any depth, a
//                                           oneOf branch and an items schema included — a dangling $ref,
//                                           not JSON: the schema does not load; the shipped one does
//   Api.Schema.Load.NoSchemaNoServer        missing / unparsable / other-version schema: an Error, the
//                                           server does not listen, and nothing dispatches; nor does a
//                                           registered method the loaded schema does not declare
//   Api.Schema.FallbacksRefused             the values handlers used to replace with a default are
//                                           -32602 with data.field, through the real registry; and
//                                           start_recording's deleted start_frame_number (a recording
//                                           numbers its frames from 0, always) is an unknown parameter
//   Api.Schema.FloatOverflowRefused         a number the params check passes as a finite double but
//                                           that is not finite as the float the handler stores (1e39)
//                                           is -32602 param_invalid with its field, for every RPC param
//                                           read as a float; nothing was written (testbed 2.1d T3a)
//   Api.Schema.ThermalStepMaximums          one over each thermal march's step maximum is -32602 with its
//                                           field: solve max_iterations 100001, spin-up max_steps 20001
//                                           (param_invalid, the schema's maximum), advance 100001 steps
//                                           (step_cap_exceeded, field seconds, data {steps, step_limit}),
//                                           a remainder step included; AT each maximum the call passes and
//                                           reaches the solver (-32007 in this empty world) (testbed 2.1d T3b);
//                                           a count that overflows a double (1e306 s at 0.001 s) is the same
//                                           refusal with no `steps` in data, never a non-finite number (T3c)
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Api.Schema;Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/RsJsonSchema.h"
#include "Api/SensorApiSubsystem.h"
#include "Core/SensorInterface.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/StaticMeshActor.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** One method "m" whose params use every keyword the checker implements. */
    const TCHAR* const KeywordSchema = TEXT(R"({
        "version": "test",
        "definitions": {
            "vec3": {"type": "array", "minItems": 3, "maxItems": 3, "items": {"type": "number"}},
            "named": {"type": "object", "required": ["name"], "properties": {"name": {"type": "string"}},
                      "additionalProperties": false}
        },
        "methods": {"m": {"errors": [], "params": {
            "type": "object", "additionalProperties": false, "required": ["need"],
            "properties": {
                "need":   {"type": "string", "description": "annotations are ignored", "default": "x"},
                "b":      {"type": "boolean"},
                "s":      {"type": "string", "minLength": 1},
                "n":      {"type": "number", "minimum": 0.1, "maximum": 10},
                "pos":    {"type": "number", "exclusiveMinimum": 0},
                "i":      {"type": "integer"},
                "e":      {"type": "string", "enum": ["Alpha", "Beta"]},
                "v":      {"$ref": "#/definitions/vec3"},
                "obj":    {"$ref": "#/definitions/named"},
                "o":      {"type": "object"},
                "list":   {"type": "array", "items": {"$ref": "#/definitions/named"}},
                "either": {"oneOf": [{"type": "string"}, {"type": "null"}]},
                "both":   {"oneOf": [{"type": "number"}, {"type": "integer"}]},
                "x-ext":  {"x-anything": [1, 2]}
            }}}}
    })");

    TSharedPtr<FJsonObject> ParseObject(const FString& Json)
    {
        TSharedPtr<FJsonObject> Obj;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
        FJsonSerializer::Deserialize(Reader, Obj);
        return Obj;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiSchemaEachKeywordTest,
    "RealisticSensors.Api.Schema.Checker.EachKeywordRefuses",
    TestFlags)
bool FRsApiSchemaEachKeywordTest::RunTest(const FString& Parameters)
{
    FString Why;
    const TSharedPtr<const FRsJsonSchema> Schema = FRsJsonSchema::Parse(KeywordSchema, Why);
    if (!TestTrue(FString::Printf(TEXT("the keyword schema parses (%s)"), *Why), Schema.IsValid())) { return false; }

    auto Check = [&](const FString& ParamsJson, FRsSchemaViolation& Out)
    {
        const TSharedPtr<FJsonObject> Params = ParseObject(ParamsJson);
        if (!Params.IsValid()) { AddError(TEXT("bad test JSON: ") + ParamsJson); return true; }
        return Schema->CheckParams(TEXT("m"), Params, Out);
    };
    auto Passes = [&](const TCHAR* What, const FString& ParamsJson)
    {
        FRsSchemaViolation V;
        TestTrue(FString::Printf(TEXT("%s passes (got: %s)"), What, *V.Message), Check(ParamsJson, V));
    };
    auto Refuses = [&](const TCHAR* What, const FString& ParamsJson, const TCHAR* Reason, const TCHAR* Field)
    {
        FRsSchemaViolation V;
        if (!TestFalse(FString::Printf(TEXT("%s: refused"), What), Check(ParamsJson, V))) { return; }
        TestEqual(FString::Printf(TEXT("%s: reason (message: %s)"), What, *V.Message), FString(V.Reason), FString(Reason));
        TestEqual(FString::Printf(TEXT("%s: field"), What), V.Field, FString(Field));
        TestTrue(FString::Printf(TEXT("%s: the message names the field ('%s')"), What, *V.Message), V.Message.Contains(Field));
    };

    Passes(TEXT("every key valid"), TEXT(R"({"need": "x", "b": true, "s": "a", "n": 0.1, "pos": 1e-9, "i": 3,
        "e": "Beta", "v": [1, 2, 3], "o": {}, "obj": {"name": "a"}, "list": [{"name": "a"}], "either": null, "both": 2.5})"));
    Passes(TEXT("only the required key"), TEXT(R"({"need": "x"})"));
    // The bounds are inclusive: a value AT its minimum or maximum is in range.
    Passes(TEXT("n at its maximum"), TEXT(R"({"need": "x", "n": 10})"));

    Refuses(TEXT("type"),                 TEXT(R"({"need": "x", "b": "yes"})"),              TEXT("param_invalid"), TEXT("b"));
    Refuses(TEXT("type integer"),         TEXT(R"({"need": "x", "i": 2.5})"),                TEXT("param_invalid"), TEXT("i"));
    Refuses(TEXT("type object"),          TEXT(R"({"need": "x", "o": [1]})"),                TEXT("param_invalid"), TEXT("o"));
    Refuses(TEXT("properties (nested)"),  TEXT(R"({"need": "x", "obj": {"name": 5}})"),      TEXT("param_invalid"), TEXT("obj.name"));
    Refuses(TEXT("required"),             TEXT(R"({"b": true})"),                            TEXT("param_missing"), TEXT("need"));
    Refuses(TEXT("required (nested)"),    TEXT(R"({"need": "x", "obj": {}})"),               TEXT("param_missing"), TEXT("obj.name"));
    Refuses(TEXT("$ref"),                 TEXT(R"({"need": "x", "v": "not an array"})"),     TEXT("param_invalid"), TEXT("v"));
    Refuses(TEXT("additionalProperties"), TEXT(R"({"need": "x", "zzz": 1})"),                TEXT("unknown_param"), TEXT("zzz"));
    // UE 5.8's reader keeps a \u0000 inside an object key: "b\u0000x" is not "b" (it was read as "b", and passed).
    Refuses(TEXT("additionalProperties: a key with a NUL"), TEXT(R"({"need": "x", "b\u0000x": true})"), TEXT("unknown_param"), TEXT("b\\u0000x"));
    Refuses(TEXT("additionalProperties (nested)"), TEXT(R"({"need": "x", "obj": {"name": "a", "extra": 1}})"), TEXT("unknown_param"), TEXT("obj.extra"));
    Refuses(TEXT("items"),                TEXT(R"({"need": "x", "list": [{"name": "a"}, {"name": 7}]})"), TEXT("param_invalid"), TEXT("list[1].name"));
    Refuses(TEXT("enum"),                 TEXT(R"({"need": "x", "e": "Gamma"})"),            TEXT("param_invalid"), TEXT("e"));
    Refuses(TEXT("minimum"),              TEXT(R"({"need": "x", "n": 0.05})"),               TEXT("param_invalid"), TEXT("n"));
    Refuses(TEXT("maximum"),              TEXT(R"({"need": "x", "n": 10.000001})"),          TEXT("param_invalid"), TEXT("n"));
    Refuses(TEXT("exclusiveMinimum"),     TEXT(R"({"need": "x", "pos": 0})"),                TEXT("param_invalid"), TEXT("pos"));
    Refuses(TEXT("minLength"),            TEXT(R"({"need": "x", "s": ""})"),                 TEXT("param_invalid"), TEXT("s"));
    Refuses(TEXT("minItems"),             TEXT(R"({"need": "x", "v": [1, 2]})"),             TEXT("param_invalid"), TEXT("v"));
    Refuses(TEXT("maxItems"),             TEXT(R"({"need": "x", "v": [1, 2, 3, 4]})"),       TEXT("param_invalid"), TEXT("v"));
    Refuses(TEXT("items (of a $ref)"),    TEXT(R"({"need": "x", "v": [1, "2", 3]})"),        TEXT("param_invalid"), TEXT("v[1]"));
    Refuses(TEXT("oneOf: none matches"),  TEXT(R"({"need": "x", "either": 5})"),             TEXT("param_invalid"), TEXT("either"));
    Refuses(TEXT("oneOf: two match"),     TEXT(R"({"need": "x", "both": 3})"),               TEXT("param_invalid"), TEXT("both"));

    // Unknown keys come first, all of them named, sorted, with what the method accepts.
    FRsSchemaViolation V;
    Check(TEXT(R"({"zeta": 1, "eta": 1})"), V);
    TestEqual(TEXT("several unknown keys: the first, sorted, is the field"), V.Field, FString(TEXT("eta")));
    TestTrue(FString::Printf(TEXT("...and the message lists them and the accepted keys (got: %s)"), *V.Message),
        V.Message.StartsWith(TEXT("unknown parameters 'eta', 'zeta' (accepts: b, both, e, either, i, list, n, need, o, obj, pos, s, v, x-ext)")));

    TestTrue(TEXT("null params are checked as no keys: the required key is missing"),
        !Schema->CheckParams(TEXT("m"), nullptr, V) && V.Field == TEXT("need"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiSchemaCaseAndFiniteTest,
    "RealisticSensors.Api.Schema.Checker.CaseAndFinite",
    TestFlags)
bool FRsApiSchemaCaseAndFiniteTest::RunTest(const FString& Parameters)
{
    FString Why;
    const TSharedPtr<const FRsJsonSchema> Schema = FRsJsonSchema::Parse(KeywordSchema, Why);
    if (!TestTrue(FString::Printf(TEXT("the keyword schema parses (%s)"), *Why), Schema.IsValid())) { return false; }
    FRsSchemaViolation V;

    // FJsonObject reads keys ignoring case, so the checker must check the key the handler will read.
    TestTrue(TEXT("a key in another case is declared"), Schema->CheckParams(TEXT("m"), ParseObject(TEXT(R"({"NEED": "x", "E": "Alpha"})")), V));
    TestFalse(TEXT("...and its value is checked"), Schema->CheckParams(TEXT("m"), ParseObject(TEXT(R"({"Need": "x", "E": "Gamma"})")), V));
    TestEqual(TEXT("...the field spelled as the schema spells it"), V.Field, FString(TEXT("e")));
    TestTrue(TEXT("a string enum value in another case matches (the handlers' parsers ignore case)"),
        Schema->CheckParams(TEXT("m"), ParseObject(TEXT(R"({"need": "x", "e": "alpha"})")), V));

    // JSON has no NaN or infinity, but a value can be one: UE's reader makes 1e999 an infinity.
    for (const double Bad : { TNumericLimits<double>::Max() * 10.0, -TNumericLimits<double>::Max() * 10.0, FMath::Sqrt(-1.0) })
    {
        TSharedPtr<FJsonObject> P = ParseObject(TEXT(R"({"need": "x"})"));
        P->SetField(TEXT("pos"), MakeShared<FJsonValueNumber>(Bad));
        TestFalse(FString::Printf(TEXT("pos = %f: refused"), Bad), Schema->CheckParams(TEXT("m"), P, V));
        TestEqual(FString::Printf(TEXT("pos = %f: field"), Bad), V.Field, FString(TEXT("pos")));
        TestTrue(FString::Printf(TEXT("pos = %f: says finite (got: %s)"), Bad, *V.Message), V.Message.Contains(TEXT("finite")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiSchemaLoadRefusesTest,
    "RealisticSensors.Api.Schema.Load.RefusesWhatItCannotCheck",
    TestFlags)
bool FRsApiSchemaLoadRefusesTest::RunTest(const FString& Parameters)
{
    struct FCase { const TCHAR* What; const TCHAR* Json; const TCHAR* Named; };
    const FCase Cases[] = {
        { TEXT("a keyword the checker does not implement (pattern)"),
          TEXT(R"({"version": "t", "methods": {"m": {"params": {"type": "object", "properties": {"s": {"type": "string", "pattern": "^a"}}}}}})"),
          TEXT("#/methods/m/params/properties/s/pattern") },
        { TEXT("an unimplemented keyword in a definition (format)"),
          TEXT(R"({"version": "t", "definitions": {"d": {"type": "string", "format": "uri"}}, "methods": {}})"),
          TEXT("#/definitions/d/format") },
        { TEXT("an unimplemented keyword in a reply schema (maxLength)"),
          TEXT(R"({"version": "t", "methods": {"m": {"returns": {"type": "string", "maxLength": 3}}}})"),
          TEXT("#/methods/m/returns/maxLength") },
        { TEXT("an unimplemented keyword inside a oneOf branch (pattern)"),
          TEXT(R"({"version": "t", "methods": {"m": {"params": {"oneOf": [{"type": "string"}, {"type": "string", "pattern": "^a"}]}}}})"),
          TEXT("#/methods/m/params/oneOf/1/pattern") },
        { TEXT("an unimplemented keyword inside an items schema (format)"),
          TEXT(R"({"version": "t", "methods": {"m": {"params": {"type": "array", "items": {"type": "string", "format": "uri"}}}}})"),
          TEXT("#/methods/m/params/items/format") },
        { TEXT("a schema-valued additionalProperties"),
          TEXT(R"({"version": "t", "methods": {"m": {"params": {"type": "object", "additionalProperties": {"type": "number"}}}}})"),
          TEXT("additionalProperties") },
        { TEXT("a tuple items"),
          TEXT(R"({"version": "t", "methods": {"m": {"params": {"type": "array", "items": [{"type": "number"}]}}}})"),
          TEXT("items") },
        { TEXT("a type list"),
          TEXT(R"({"version": "t", "methods": {"m": {"params": {"type": ["string", "null"]}}}})"),
          TEXT("type") },
        { TEXT("a $ref to nothing"),
          TEXT(R"({"version": "t", "methods": {"m": {"params": {"$ref": "#/definitions/missing"}}}})"),
          TEXT("$ref") },
        { TEXT("an unexpected method key"),
          TEXT(R"({"version": "t", "methods": {"m": {"parameters": {}}}})"),
          TEXT("parameters") },
        { TEXT("not JSON"), TEXT("{ not json"), TEXT("not a JSON object") },
    };
    for (const FCase& C : Cases)
    {
        FString Why;
        TestFalse(FString::Printf(TEXT("%s: refused"), C.What), FRsJsonSchema::Parse(C.Json, Why).IsValid());
        TestTrue(FString::Printf(TEXT("%s: the reason names '%s' (got: %s)"), C.What, C.Named, *Why), Why.Contains(C.Named));
    }

    FString Why;
    TestTrue(TEXT("x- keys and annotations are ignored"), FRsJsonSchema::Parse(TEXT(
        R"({"version": "t", "x-top": 1, "methods": {"m": {"x-worst-case-seconds": 3, "params": {"type": "object",)"
        R"( "title": "T", "description": "D", "default": {}, "examples": [{"pattern": 1}], "x-note": {"format": 1}}}}})"), Why).IsValid());

    // The shipped schema uses only what the checker implements, at this build's version.
    const TSharedPtr<const FRsJsonSchema> Shipped = FRsJsonSchema::LoadFile(FRsJsonSchema::DefaultPath(), Why);
    if (!TestTrue(FString::Printf(TEXT("the shipped schema loads from %s (%s)"), *FRsJsonSchema::DefaultPath(), *Why), Shipped.IsValid()))
    {
        return false;
    }
    TestEqual(TEXT("...at SchemaVersion"), Shipped->GetVersion(), FString(USensorApiSubsystem::SchemaVersion));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiSchemaNoSchemaNoServerTest,
    "RealisticSensors.Api.Schema.Load.NoSchemaNoServer",
    TestFlags)
bool FRsApiSchemaNoSchemaNoServerTest::RunTest(const FString& Parameters)
{
    using RealisticSensorsTests::WriteTestSchemaFile;
    USensorApiSubsystem* Sub = NewObject<USensorApiSubsystem>(GetTransientPackage());
    int32 Calls = 0;
    Sub->RegisterMethod(TEXT("probe"), [&Calls](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        ++Calls;
        return MakeShared<FJsonObject>();
    });
    AddExpectedMessagePlain(TEXT("cannot load the RPC schema"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 4);
    AddExpectedMessagePlain(TEXT("no RPC schema loaded"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 4);

    const FString Probe = TEXT(R"("methods": {"probe": {"params": {"type": "object", "additionalProperties": false}}})");
    const TPair<const TCHAR*, FString> Bad[] = {
        { TEXT("missing"),       FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("RsSchemaTests"), TEXT("no-such.schema.json")) },
        { TEXT("unparsable"),    WriteTestSchemaFile(TEXT("broken.schema.json"), TEXT("{ \"version\": ")) },
        { TEXT("other version"), WriteTestSchemaFile(TEXT("old.schema.json"), TEXT("{\"version\": \"1999-01-01.1\", ") + Probe + TEXT("}")) },
        { TEXT("unimplemented keyword"), WriteTestSchemaFile(TEXT("pattern.schema.json"), FString::Printf(
            TEXT("{\"version\": \"%s\", \"methods\": {\"probe\": {\"params\": {\"type\": \"object\", \"propertyNames\": {}}}}}"),
            USensorApiSubsystem::SchemaVersion)) },
    };
    for (const TPair<const TCHAR*, FString>& B : Bad)
    {
        TestFalse(FString::Printf(TEXT("%s schema: LoadSchema fails"), B.Key), Sub->LoadSchema(B.Value));
        TestFalse(FString::Printf(TEXT("%s schema: the server does not listen"), B.Key), Sub->StartListening());
        int32 Code = 0;
        FString Msg;
        TestFalse(FString::Printf(TEXT("%s schema: nothing dispatches"), B.Key), Sub->InvokeMethod(TEXT("probe"), nullptr, Code, Msg).IsValid());
        TestEqual(FString::Printf(TEXT("%s schema: -32603 (%s)"), B.Key, *Msg), Code, -32603);
    }
    TestEqual(TEXT("the handler never ran unchecked"), Calls, 0);

    // A schema that loads: the same call dispatches.
    TestTrue(TEXT("a valid schema loads"), RealisticSensorsTests::LoadTestSchema(Sub,
        TEXT(R"("probe": {"params": {"type": "object", "additionalProperties": false}})")));
    int32 Code = 0;
    FString Msg;
    TestTrue(FString::Printf(TEXT("...and the call dispatches (%d %s)"), Code, *Msg), Sub->InvokeMethod(TEXT("probe"), nullptr, Code, Msg).IsValid());
    TestEqual(TEXT("...to the handler"), Calls, 1);

    // A registered method the loaded schema does not declare dispatches nothing: -32603
    // schema_unavailable, on the /rpc route and through InvokeMethod, and its handler never runs.
    int32 UnlistedCalls = 0;
    Sub->RegisterMethod(TEXT("unlisted"), [&UnlistedCalls](const TSharedPtr<FJsonObject>&) -> FRsRpcReply
    {
        ++UnlistedCalls;
        return MakeShared<FJsonObject>();
    });
    TestFalse(TEXT("a method the schema does not declare: nothing dispatches"), Sub->InvokeMethod(TEXT("unlisted"), nullptr, Code, Msg).IsValid());
    TestEqual(FString::Printf(TEXT("...-32603 (%s)"), *Msg), Code, -32603);
    const RealisticSensorsTests::FRpcReply Wire = RealisticSensorsTests::PostRpc(Sub,
        TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "unlisted"})"));
    TestEqual(TEXT("...on the /rpc route too"), Wire.ErrorCode(), -32603);
    TestEqual(TEXT("...data.reason"), Wire.ErrorDataString(TEXT("reason")), FString(TEXT("schema_unavailable")));
    TestTrue(FString::Printf(TEXT("...the message says the schema does not declare it ('%s')"), *Wire.ErrorMessage()),
        Wire.ErrorMessage().Contains(TEXT("the schema does not declare it")));
    TestEqual(TEXT("...and its handler never ran"), UnlistedCalls, 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiSchemaFallbacksRefusedTest,
    "RealisticSensors.Api.Schema.FallbacksRefused",
    TestFlags)
bool FRsApiSchemaFallbacksRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    const FString Host = Fx.HostActor->GetName();

    // Each of these used to reach its handler, which replaced the value with a default and SUCCEEDED
    // (or, for the thermal caps, ran the solver at 1): a caller's mistake became a different request.
    auto Refused = [&](const TCHAR* What, const FString& Method, const FString& ParamsJson, const TCHAR* Field)
    {
        const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "%s", "params": %s})"), *Method, *ParamsJson));
        TestEqual(FString::Printf(TEXT("%s: -32602 (%s)"), What, *R.ErrorMessage()), R.ErrorCode(), -32602);
        TestEqual(FString::Printf(TEXT("%s: data.field"), What), R.ErrorDataString(TEXT("field")), FString(Field));
        TestEqual(FString::Printf(TEXT("%s: data.reason"), What), R.ErrorDataString(TEXT("reason")), FString(TEXT("param_invalid")));
    };

    Refused(TEXT("attach_controller tick_policy 'bogus' (was EveryFrame)"), TEXT("attach_controller"),
        FString::Printf(TEXT(R"({"actor_id": "%s", "name": "SchemaCtl", "auto_start": false, "tick_policy": "bogus"})"), *Host), TEXT("tick_policy"));
    Refused(TEXT("attach_controller Tick_Policy 'bogus' (a key in another case is checked)"), TEXT("attach_controller"),
        FString::Printf(TEXT(R"({"actor_id": "%s", "name": "SchemaCtl", "auto_start": false, "Tick_Policy": "bogus"})"), *Host), TEXT("tick_policy"));
    for (const TCHAR* Rate : { TEXT("0"), TEXT("-5"), TEXT("0.05"), TEXT("1e999") })
    {
        Refused(*FString::Printf(TEXT("attach_controller capture_rate_hz %s (was 0.1 Hz)"), Rate), TEXT("attach_controller"),
            FString::Printf(TEXT(R"({"actor_id": "%s", "name": "SchemaCtl", "auto_start": false, "capture_rate_hz": %s})"), *Host, Rate), TEXT("capture_rate_hz"));
    }
    Refused(TEXT("start_recording mode 'bogus' (was FixedTimestep)"), TEXT("start_recording"),
        TEXT(R"({"mode": "bogus", "output_path": "RealisticSensorsTests", "session_name": "SchemaFallback"})"), TEXT("mode"));
    Refused(TEXT("start_recording backlog_policy 'sometimes' (testbed perf 3d step 7)"), TEXT("start_recording"),
        TEXT(R"({"backlog_policy": "sometimes", "output_path": "RealisticSensorsTests", "session_name": "SchemaFallback"})"), TEXT("backlog_policy"));
    Refused(TEXT("start_recording force 'yes' (was false)"), TEXT("start_recording"),
        TEXT(R"({"force": "yes", "output_path": "RealisticSensorsTests", "session_name": "SchemaFallback"})"), TEXT("force"));
    // start_frame_number is deleted (a recording is one start to one stop, numbered from 0): a caller that still sends
    // it, even as 0, is refused as any undeclared key is, by the params check, and no session starts (below).
    {
        const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api,
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "start_recording", "params": {"start_frame_number": 0, "output_path": "RealisticSensorsTests", "session_name": "SchemaFallback"}})"));
        TestEqual(FString::Printf(TEXT("start_recording start_frame_number 0: -32602 (%s)"), *R.ErrorMessage()), R.ErrorCode(), -32602);
        TestEqual(TEXT("start_recording start_frame_number 0: data.field"), R.ErrorDataString(TEXT("field")), FString(TEXT("start_frame_number")));
        TestEqual(TEXT("start_recording start_frame_number 0: data.reason"), R.ErrorDataString(TEXT("reason")), FString(TEXT("unknown_param")));
    }
    Refused(TEXT("solve_thermal_steady_state max_iterations 0 (was 1)"), TEXT("solve_thermal_steady_state"),
        TEXT(R"({"max_iterations": 0})"), TEXT("max_iterations"));
    Refused(TEXT("thermal_diurnal_spinup max_steps -3 (was 1)"), TEXT("thermal_diurnal_spinup"),
        TEXT(R"({"target_hour": 12, "max_steps": -3})"), TEXT("max_steps"));
    Refused(TEXT("set_actor_tags mode 'bogus' (was 'set')"), TEXT("set_actor_tags"),
        FString::Printf(TEXT(R"({"actor_id": "%s", "tags": [], "mode": "bogus"})"), *Host), TEXT("mode"));
    Refused(TEXT("set_actor_transform location of two numbers (was the current location)"), TEXT("set_actor_transform"),
        FString::Printf(TEXT(R"({"actor_id": "%s", "location": [1, 2]})"), *Host), TEXT("location"));
    Refused(TEXT("set_actor_transform a location item that is a string (was read as the number)"), TEXT("set_actor_transform"),
        FString::Printf(TEXT(R"({"actor_id": "%s", "location": [1, "2", 3]})"), *Host), TEXT("location[1]"));
    Refused(TEXT("attach_sensor relative_location of two numbers (was the origin)"), TEXT("attach_sensor"),
        FString::Printf(TEXT(R"({"actor_id": "%s", "type_name": "IMUSensor", "relative_location": [1, 2]})"), *Host), TEXT("relative_location"));
    // These two were refused by their handlers already; the schema now refuses them first, with the same field.
    Refused(TEXT("get_thermal_inputs actor '' (minLength)"), TEXT("get_thermal_inputs"), TEXT(R"({"actor": ""})"), TEXT("actor"));
    Refused(TEXT("set_actor_target speed 0 (exclusiveMinimum)"), TEXT("set_actor_target"),
        FString::Printf(TEXT(R"({"actor_id": "%s", "location": [0, 0, 0], "speed": 0, "tolerance": 1})"), *Host), TEXT("speed"));

    // Nothing above left a session or a controller behind.
    TSharedPtr<FJsonObject> None = MakeShared<FJsonObject>();
    int32 Code = 0;
    FString Msg;
    const TSharedPtr<FJsonObject> Status = Api->InvokeMethod(TEXT("get_recording_status"), None, Code, Msg);
    bool bRecording = true;
    TestTrue(TEXT("no session was started"), Status.IsValid() && Status->TryGetBoolField(TEXT("is_recording"), bRecording) && !bRecording);
    TArray<USensorController*> Controllers;
    Fx.HostActor->GetComponents(Controllers);
    TestEqual(TEXT("no controller was attached (the fixture's own only)"), Controllers.Num(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiSchemaFloatOverflowRefusedTest,
    "RealisticSensors.Api.Schema.FloatOverflowRefused",
    TestFlags)
bool FRsApiSchemaFloatOverflowRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    const FString Host = Fx.HostActor->GetName();
    auto Post = [&](const FString& Method, const FString& ParamsJson)
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "%s", "params": %s})"), *Method, *ParamsJson));
    };

    // 1e39 is a finite double (the params check passes it) and +inf as a float; -1e39 is -inf.
    struct FCase { const TCHAR* Method; FString Params; const TCHAR* Field; };
    const FCase Cases[] = {
        // set_environment's fields with no upper clamp (RS ADR-0048): the handler's reader refuses, with the path.
        { TEXT("set_environment"), TEXT(R"({"world": {"weather": {"precipitation_rate_mm_per_h": 1e39}}})"), TEXT("world.weather.precipitation_rate_mm_per_h") },
        { TEXT("set_environment"), TEXT(R"({"world": {"climate": {"solar_bulk_gain_c": 1e39}}})"), TEXT("world.climate.solar_bulk_gain_c") },
        { TEXT("set_environment"), TEXT(R"({"world": {"weather": {"wind_velocity_m_per_s": [0, -1e39, 0]}}})"), TEXT("world.weather.wind_velocity_m_per_s") },
        { TEXT("pin_thermal_level"), TEXT(R"({"scope": "type", "name": "FloatOverflowPinned", "temp_c": 1e39})"), TEXT("temp_c") },
        { TEXT("solve_thermal_steady_state"), TEXT(R"({"tolerance_c": 1e39})"), TEXT("tolerance_c") },
        { TEXT("solve_thermal_steady_state"), TEXT(R"({"internal_step_s": 1e39})"), TEXT("internal_step_s") },
        { TEXT("advance_thermal_seconds"), TEXT(R"({"seconds": 1, "internal_step_s": 1e39})"), TEXT("internal_step_s") },
        { TEXT("thermal_diurnal_spinup"), TEXT(R"({"target_hour": 1e39})"), TEXT("target_hour") },
        { TEXT("thermal_diurnal_spinup"), TEXT(R"({"target_hour": 1, "from_hour": -1e39})"), TEXT("from_hour") },
        { TEXT("thermal_diurnal_spinup"), TEXT(R"({"target_hour": 1, "internal_step_s": 1e39})"), TEXT("internal_step_s") },
        { TEXT("start_recording"), TEXT(R"({"timestep_seconds": 1e39, "output_path": "RealisticSensorsTests", "session_name": "FloatOverflow"})"), TEXT("timestep_seconds") },
        { TEXT("attach_controller"), FString::Printf(TEXT(R"({"actor_id": "%s", "name": "FloatOverflowCtl", "auto_start": false, "capture_rate_hz": 1e39})"), *Host), TEXT("capture_rate_hz") },
        { TEXT("set_actor_target"), FString::Printf(TEXT(R"({"actor_id": "%s", "location": [0, 0, 0], "speed": 1e39, "tolerance": 1})"), *Host), TEXT("speed") },
    };
    for (const FCase& C : Cases)
    {
        const RealisticSensorsTests::FRpcReply R = Post(C.Method, C.Params);
        const FString What = FString::Printf(TEXT("%s %s"), C.Method, C.Field);
        TestEqual(FString::Printf(TEXT("%s: -32602 (%s)"), *What, *R.ErrorMessage()), R.ErrorCode(), -32602);
        TestEqual(FString::Printf(TEXT("%s: data.reason"), *What), R.ErrorDataString(TEXT("reason")), FString(TEXT("param_invalid")));
        TestEqual(FString::Printf(TEXT("%s: data.field"), *What), R.ErrorDataString(TEXT("field")), FString(C.Field));
    }

    // A config value for a float property: the path does not apply, so strict attach_sensor refuses it.
    {
        AActor* CamHost = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
        if (!TestNotNull(TEXT("the camera host spawned"), CamHost)) { return false; }
        const RealisticSensorsTests::FRpcReply R = Post(TEXT("attach_sensor"), FString::Printf(
            TEXT(R"({"actor_id": "%s", "type_name": "SceneCaptureSensor", "name": "FloatOverflowCam", "control_mode": "Manual", "config": {"FOVAngle": 1e39}})"),
            *CamHost->GetName()));
        TestEqual(FString::Printf(TEXT("attach_sensor config FOVAngle 1e39: -32004 (%s)"), *R.ErrorMessage()), R.ErrorCode(), -32004);
        TestEqual(TEXT("...data.field"), R.ErrorDataString(TEXT("field")), FString(TEXT("config.FOVAngle")));
        TestEqual(TEXT("...and no sensor is left on the host"), CamHost->GetComponentsByInterface(USensorInterface::StaticClass()).Num(), 0);
    }

    // Nothing was written: the refused pin made no level (a pin now finds none), no session, no controller.
    {
        const RealisticSensorsTests::FRpcReply Pin = Post(TEXT("pin_thermal_level"), TEXT(R"({"scope": "type", "name": "FloatOverflowPinned", "temp_c": 20})"));
        const TSharedPtr<FJsonObject>* Result = nullptr;
        bool bExisted = true;
        TestTrue(FString::Printf(TEXT("the refused pin made no level (%d %s)"), Pin.ErrorCode(), *Pin.ErrorMessage()),
            Pin.Body.IsValid() && Pin.Body->TryGetObjectField(TEXT("result"), Result) && (*Result)->TryGetBoolField(TEXT("existed"), bExisted) && !bExisted);
    }
    TSharedPtr<FJsonObject> None = MakeShared<FJsonObject>();
    int32 Code = 0;
    FString Msg;
    const TSharedPtr<FJsonObject> Status = Api->InvokeMethod(TEXT("get_recording_status"), None, Code, Msg);
    bool bRecording = true;
    TestTrue(TEXT("no session was started"), Status.IsValid() && Status->TryGetBoolField(TEXT("is_recording"), bRecording) && !bRecording);
    TArray<USensorController*> Controllers;
    Fx.HostActor->GetComponents(Controllers);
    TestEqual(TEXT("no controller was attached (the fixture's own only)"), Controllers.Num(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiSchemaThermalStepMaximumsTest,
    "RealisticSensors.Api.Schema.ThermalStepMaximums",
    TestFlags)
bool FRsApiSchemaThermalStepMaximumsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;   // no thermal component and no level: nothing to integrate
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    auto Post = [&](const TCHAR* Method, const TCHAR* ParamsJson)
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "%s", "params": %s})"), Method, ParamsJson));
    };
    auto NumberOf = [](const RealisticSensorsTests::FRpcReply& R, const TCHAR* Key)
    {
        double V = -1.0;
        if (const TSharedPtr<FJsonObject> Data = R.ErrorData()) { Data->TryGetNumberField(Key, V); }
        return V;
    };

    // One over: refused before anything runs, with the field that is over.
    struct FOver { const TCHAR* Method; const TCHAR* Params; const TCHAR* Field; const TCHAR* Reason; };
    const FOver Over[] = {
        { TEXT("solve_thermal_steady_state"), TEXT(R"({"max_iterations": 100001})"), TEXT("max_iterations"), TEXT("param_invalid") },
        { TEXT("thermal_diurnal_spinup"), TEXT(R"({"target_hour": 12, "max_steps": 20001})"), TEXT("max_steps"), TEXT("param_invalid") },
        { TEXT("advance_thermal_seconds"), TEXT(R"({"seconds": 100001, "internal_step_s": 1})"), TEXT("seconds"), TEXT("step_cap_exceeded") },
        // 100000 full steps and a 0.5 s remainder: the remainder is a step too.
        { TEXT("advance_thermal_seconds"), TEXT(R"({"seconds": 100000.5, "internal_step_s": 1})"), TEXT("seconds"), TEXT("step_cap_exceeded") },
    };
    for (const FOver& C : Over)
    {
        const RealisticSensorsTests::FRpcReply R = Post(C.Method, C.Params);
        TestEqual(FString::Printf(TEXT("%s %s: -32602 (%s)"), C.Method, C.Params, *R.ErrorMessage()), R.ErrorCode(), -32602);
        TestEqual(FString::Printf(TEXT("%s %s: data.field"), C.Method, C.Params), R.ErrorDataString(TEXT("field")), FString(C.Field));
        TestEqual(FString::Printf(TEXT("%s %s: data.reason"), C.Method, C.Params), R.ErrorDataString(TEXT("reason")), FString(C.Reason));
    }
    {
        const RealisticSensorsTests::FRpcReply R = Post(TEXT("advance_thermal_seconds"), TEXT(R"({"seconds": 100001, "internal_step_s": 1})"));
        TestEqual(TEXT("advance: data.steps is the count it would have run"), NumberOf(R, TEXT("steps")), 100001.0);
        TestEqual(TEXT("advance: data.step_limit"), NumberOf(R, TEXT("step_limit")), 100000.0);
    }
    {
        // A span whose step count overflows a double (1e306 / 0.001 is +inf): the same refusal, and no
        // non-finite number in data — `steps` is left out (testbed 2.1d T3c).
        const RealisticSensorsTests::FRpcReply R = Post(TEXT("advance_thermal_seconds"), TEXT(R"({"seconds": 1e306, "internal_step_s": 0.001})"));
        TestEqual(FString::Printf(TEXT("advance 1e306 s: -32602 (%s)"), *R.ErrorMessage()), R.ErrorCode(), -32602);
        TestEqual(TEXT("advance 1e306 s: data.reason"), R.ErrorDataString(TEXT("reason")), FString(TEXT("step_cap_exceeded")));
        TestEqual(TEXT("advance 1e306 s: data.field"), R.ErrorDataString(TEXT("field")), FString(TEXT("seconds")));
        const TSharedPtr<FJsonObject> Data = R.ErrorData();
        TestTrue(TEXT("advance 1e306 s: data has no `steps`"), Data.IsValid() && !Data->HasField(TEXT("steps")));
        TestEqual(TEXT("advance 1e306 s: data.step_limit"), NumberOf(R, TEXT("step_limit")), 100000.0);
    }

    // At the maximum: the params check passes and the solver is reached, which finds nothing to integrate here.
    const TCHAR* AtMax[][2] = {
        { TEXT("solve_thermal_steady_state"), TEXT(R"({"max_iterations": 100000})") },
        { TEXT("thermal_diurnal_spinup"), TEXT(R"({"target_hour": 12, "max_steps": 20000})") },
        { TEXT("advance_thermal_seconds"), TEXT(R"({"seconds": 100000, "internal_step_s": 1})") },
    };
    for (const auto& C : AtMax)
    {
        const RealisticSensorsTests::FRpcReply R = Post(C[0], C[1]);
        TestEqual(FString::Printf(TEXT("%s %s: reaches the solver, -32007 (%s)"), C[0], C[1], *R.ErrorMessage()), R.ErrorCode(), -32007);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
