// ==========================================================================
// RealisticSensors Plugin - THE way RS writes a JSON object as text
// ==========================================================================
// PURPOSE:
//   One function every RS JSON writer goes through — the RPC replies, every per-frame metadata
//   file and sensor_config.json, TrackedActors, the frame costs, the segmentation instance map, the
//   actor-names reports. It writes exactly what the engine's FJsonSerializer writes, with one
//   difference: a number that is not finite (NaN, +inf, -inf) is written as `null`. Beside it, how a
//   reader takes an object KEY whole (KeyString) and names one holding a NUL (KeyForMessage).
//
// NOTE (testbed 2.1i, the owner's decision 2026-11-01): the engine's print policy formats a
//   number with `%g` / `%.17g` (Json/Public/Policies/JsonPrintPolicy.h, WriteFloat / WriteDouble),
//   so a NaN goes out as bare `nan` and an infinity as `inf` — not JSON. Python's `json.loads`
//   (rs_client) rejects the whole reply or file, so one bad number made a whole reply, or a whole
//   frame's metadata, unreadable. `null` is the JSON for "no number here".
//   What reaches a client depends on the build, for an RPC reply: the server checks every reply
//   against its schema BEFORE it is written (RsJsonSchema, ADR-0044), and checks a non-finite number
//   as the null it will be. Where the schema allows null (get_thermal_inputs' inputs, outputs and provenance) the
//   reply goes out with null, in every build. Where it says number, an editor build replaces the
//   reply with -32603 reply_schema, a packaged non-shipping build logs an Error and sends it with
//   null, and a shipping build sends it with null unchecked. Files (metadata and the rest) are not
//   schema-checked: they carry null.
//   A writer that bypasses this function brings `nan` back: route every new one through it.
//   Tests: RealisticSensors.Api.Schema.Reply.NonFiniteIsNull (an RPC reply), RealisticSensors.Export.
//   MetadataNonFiniteIsNull (per-frame metadata, pretty and condensed).
// ==========================================================================
#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace RS::Json
{
    /** The layout of the text, as the engine's two print policies lay it out. */
    enum class EStyle : uint8
    {
        /** TPrettyJsonPrintPolicy: one member per line, tab-indented — the engine default. */
        Pretty,
        /** TCondensedJsonPrintPolicy: one line, no whitespace. */
        Condensed,
    };

    /**
     * Write a JSON object as text: the engine's FJsonSerializer output for the same object and
     * style, byte for byte, except that a non-finite number is written as `null`.
     *
     * @param Object  The object to write.
     * @param Style   Pretty (the engine default, what TJsonWriterFactory<>::Create gives) or Condensed.
     * @return The JSON text.
     */
    REALISTICSENSORS_API FString Serialize(const TSharedRef<FJsonObject>& Object, EStyle Style = EStyle::Pretty);

    /**
     * A key of an FJsonObject's Values as an FString, every character of it.
     *
     * NOTE: UE 5.8's JSON reader keeps a "\u0000" escape inside an object key: the key is a UE::FSharedString
     * holding its full length. `FString(*Key)` stops at that NUL, so {"trial\u0000junk": ..} was read as
     * `trial` and a key rule never saw the NUL (RS ADR-0047; ADR-0044 decision 6: the checker checks what
     * the handler reads, so both read the whole key). Convert every key a caller sent through this. `*Key` and `Len()` exist on FString keys too.
     * Tests: RealisticSensors.Context.Rpc.Refusals, Api.Schema.Checker.EachKeywordRefuses,
     * Api.ConfigSetsWholeArrays.
     *
     * @param Key  The key (UE::FSharedString in UE 5.8, FString before).
     * @return The key at its full length, a NUL inside it kept.
     */
    template <typename KeyType>
    FString KeyString(const KeyType& Key)
    {
        return FString::ConstructFromPtrSize(*Key, Key.Len());
    }

    /**
     * A key as a refusal names it: each NUL inside it written as the escape `\u0000` it was sent as. A
     * message (and the JSON writer, which stops a string at a NUL) would otherwise show `trial` for
     * "trial\u0000junk" and name a key the caller did not send.
     *
     * @param Key  The key, as KeyString gave it.
     * @return The key, with no NUL in it.
     */
    REALISTICSENSORS_API FString KeyForMessage(const FString& Key);
}
