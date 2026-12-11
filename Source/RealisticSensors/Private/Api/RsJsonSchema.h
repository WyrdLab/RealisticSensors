// RsJsonSchema.h
//
// The RS control API's schema (Schema/rs_api.schema.json), loaded once when USensorApiSubsystem
// starts, and the checker that runs every call's params against its method's `params` schema
// BEFORE the handler, and — in a non-shipping build — each reply against its `returns` schema
// AFTER it (testbed 2.1d D1, D2, B1, B3; ADR-0044: the schema is the contract). The schema is the
// one description of every parameter: the handlers no longer each re-check what it says.
//
// The checker implements exactly the JSON Schema keywords the schema uses, and nothing else:
//   type, properties, required, $ref, additionalProperties (a boolean), items (one schema), enum,
//   minimum, maximum, exclusiveMinimum, minLength, minItems, maxItems, oneOf.
// Ignored, and only these: the annotations description, default, examples, title, and any key
// starting "x-". Loading FAILS on any other keyword, or on one of these in a shape the checker
// does not implement (a schema-valued additionalProperties, a tuple items): a keyword the checker
// skipped would be a check the schema promises and the server does not make.
//
// RS's dialect, where it departs from plain JSON Schema (each a NOTE at the code):
//   - property names match ignoring case, and so do string enum values: FJsonObject's field lookup
//     ignores case, so the handler reads a differently-cased key, and the handlers' enum parsers
//     ignore case (set_environment reads clear_sky_model "Fixed" as "fixed").
//   - a number in PARAMS must be finite: JSON cannot carry NaN or an infinity, but UE's reader turns
//     an overflowing literal (1e999) into one.
//   - a non-finite number in a REPLY is checked as the `null` it is written as (RS::Json::Serialize):
//     it passes only where the schema allows null (oneOf number / null), and is refused as "got null"
//     wherever the schema says number (review fix, 2026-11-01).
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

/** Why a value failed its schema: what the dispatcher sends as the error's data and message. */
struct FRsSchemaViolation
{
    /** data.reason (RsReason::UnknownParam, ParamMissing or ParamInvalid). */
    const TCHAR* Reason = nullptr;
    /** data.field: the value's path in params, members dotted, array items indexed ("location[1]"). */
    FString Field;
    /** The message, without the method name. */
    FString Message;
};

/** The parsed schema and its checker. Immutable once parsed; shared by the subsystem. */
class REALISTICSENSORS_API FRsJsonSchema
{
public:
    /** Parse a schema document and check every keyword in it against the implemented set.
     *  @param Text      The schema's JSON text.
     *  @param OutError  Why it was refused (not JSON; a keyword the checker does not implement,
     *                   with its path; a $ref that resolves to nothing; no `methods`).
     *  @return The schema, or null with OutError set. */
    static TSharedPtr<const FRsJsonSchema> Parse(const FString& Text, FString& OutError);

    /** Read and Parse a schema file.
     *  @param Path      The file.
     *  @param OutError  Why it was refused, the path named.
     *  @return The schema, or null with OutError set. */
    static TSharedPtr<const FRsJsonSchema> LoadFile(const FString& Path, FString& OutError);

    /** Where the server reads its schema: <plugin base dir>/Schema/rs_api.schema.json. The plugin
     *  base dir is IPluginManager's, in the editor and in a packaged build alike; the Build.cs
     *  stages the file there for a packaged build (RuntimeDependencies).
     *  @return The path, or empty when the plugin is not found. */
    static FString DefaultPath();

    /** @return The schema's top-level `version`. */
    FString GetVersion() const;

    /** @return True when the schema declares the method, its name compared with case. */
    bool HasMethod(const FString& Method) const;

    /** Check a call's params against the method's `params` schema. Null params are checked as an
     *  empty object (no keys). A method with no `params` schema takes none.
     *  @param Method  The method; must be one HasMethod finds.
     *  @param Params  The call's params object, or null.
     *  @param Out     The first violation found, when there is one.
     *  @return True when the params are valid. */
    bool CheckParams(const FString& Method, const TSharedPtr<FJsonObject>& Params, FRsSchemaViolation& Out) const;

    /** Check a success reply against the method's `returns` schema (the reply check, ADR-0044). The
     *  same keywords and dialect as CheckParams; a violation's field is its path in the reply, rooted
     *  at "result" ("result.sensors[0].location"). A method with no `returns` schema accepts any reply.
     *  @param Method  The method; must be one HasMethod finds.
     *  @param Result  The reply's `result` object; null passes (there is nothing to check).
     *  @param Out     The first violation found, when there is one.
     *  @return True when the reply matches. */
    bool CheckResult(const FString& Method, const TSharedPtr<FJsonObject>& Result, FRsSchemaViolation& Out) const;

    /** Check an error's `data` against definitions.error_data, when the schema defines it (the shipped
     *  schema does: `reason` required, `field` a string, `fields` an array of strings, `output` a
     *  string). A violation's field is rooted at "error.data".
     *  @param Data  The error's data; null passes.
     *  @param Out   The first violation found, when there is one.
     *  @return True when the data matches, or the schema gives it no shape. */
    bool CheckErrorData(const TSharedPtr<FJsonObject>& Data, FRsSchemaViolation& Out) const;

private:
    TSharedPtr<FJsonObject> Root;

    /** The schema node `$ref` names ("#/definitions/<name>"), or null. */
    TSharedPtr<FJsonObject> Resolve(const FString& Ref) const;

    /** bReply: the value is a reply's, not a call's params — the wording of an undeclared key differs, and a
     *  non-finite number is checked as the null the reply will carry. */
    bool CheckValue(const TSharedPtr<FJsonObject>& Node, const TSharedPtr<FJsonValue>& Value, const FString& Path,
                    int32 Depth, bool bReply, FRsSchemaViolation& Out) const;
    bool CheckObject(const TSharedPtr<FJsonObject>& Node, const TSharedPtr<FJsonObject>& Object, const FString& Path,
                     int32 Depth, bool bReply, FRsSchemaViolation& Out) const;
};
