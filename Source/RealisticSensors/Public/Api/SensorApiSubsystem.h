// SensorApiSubsystem.h
//
// Hosts a UE-native HTTP+JSON-RPC server exposing RS's runtime control surface
// to external Python clients. The server is a UE FHttpServerModule listener
// bound to POST /rpc with JSON-RPC 2.0 envelopes; lifecycle is tied to the
// world (started at world begin play, stopped at deinit).
//
// SCHEMA: dictated by RealisticSensors/Schema/rs_api.schema.json, which the server LOADS at
// Initialize (LoadSchema; Private/Api/RsJsonSchema.h). The dispatcher checks every call's params
// against its method's params schema before the handler runs — unknown keys, types, enums,
// bounds, required keys, array sizes — and refuses a violation with -32602 and data {reason,
// field}. Without a loaded schema the server does not listen and dispatches nothing. In a
// non-shipping build it checks each reply against the method's `returns` schema too (CheckReply).
// ADR-0044: the schema is the contract.
//
// LIFECYCLE: M3.1 wires up the listener and dispatcher; M3.2 fills in the
// per-method handlers. M3.3 adds nested struct path reflection used by the
// configure_sensor handler.
//
// THREADING: FHttpServerModule invokes handlers on the game thread, so RPC
// implementations can touch UObjects directly without marshaling.
//
// SECURITY: the default is a loopback bind with no token, and console exec OFF (it needs
// bEnableConsoleExec AND an ApiToken, on any bind: IsConsoleExecAllowed). A loopback bind
// trusts every LOCAL PROCESS (one already has the machine) — it does NOT make every local
// request trustworthy: a web page open in a browser on the same machine can POST to a
// loopback listener. /rpc therefore refuses, before anything else, a request carrying an
// `Origin` header (a browser adds one to every cross-origin POST; rs_client and other
// non-browser clients send none) with HTTP 403, and a request whose Content-Type is not
// application/json (what a page can send without a CORS preflight is text/plain or a form
// type) with HTTP 415 — ClassifyRequestHeaders. A non-loopback bind MUST set ApiToken: without one
// the server does not listen (MayListen, on the bind the listener really gets: EffectiveBindAddress).
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "HttpRouteHandle.h"
#include "HttpResultCallback.h"   // FHttpResultCallback is a typedef, not a struct — forward-declaration won't work
#include "Templates/Function.h"
#include "Dom/JsonObject.h"
#include "Internationalization/LocKeyFuncs.h"   // FLocKeyMapFuncs: FString keys compared with case
#include "SensorApiSubsystem.generated.h"

class FRsJsonSchema;
class IHttpRouter;
struct FHttpServerRequest;

/** Why /rpc refuses a request on its headers alone (USensorApiSubsystem::ClassifyRequestHeaders). */
enum class ERsRpcHeaderRefusal : uint8
{
    None,
    /** It carries an Origin header: sent by a browser on behalf of a web page. */
    BrowserOrigin,
    /** Its Content-Type is absent or not application/json. */
    ContentType,
};

/** How a sensor-config write by RPC (attach_sensor's and configure_sensor's `config`) treats a property that can name a
 *  place on disk (USensorApiSubsystem::RpcPathRule; testbed 2.3 step 1 fix round). */
enum class ERsRpcPathRule : uint8
{
    /** Not a path: written like any other property. */
    None,
    /** Never written by an RPC caller: FSensorCommonSettings::OutputPath (a session or a controller gives a sensor its
     *  folder) and an FFilePath or FDirectoryPath, or a member of one. */
    Refused,
    /** A folder below the sensor's own (Subfolder, MetadataSubfolder): written only when it is one
     *  (USensorApiSubsystem::IsRpcSubfolder). */
    Subfolder,
};

/** A JSON-RPC error, as a handler or the dispatcher returns it (testbed 2.1d A1). Data, when set,
 *  goes out as the error's `data` member: {reason, field, ...}. Every reason the server sends is
 *  in Private/Api/SensorApiReasons.h, and the schema's definitions.error_data describes each one
 *  and the extra keys it carries. */
struct FRsRpcError
{
    int32 Code = 0;
    FString Message;
    TSharedPtr<FJsonObject> Data;

    FRsRpcError() = default;

    /** @param InCode     The JSON-RPC error code.
     *  @param InMessage  The human-readable message.
     *  @param Reason     data.reason: what went wrong, as a client branches on it.
     *  @param Field      data.field: the path in params of the one value at fault, dotted
     *                    ("actor_id", "config.ImageWidth"); empty = no field key. */
    FRsRpcError(int32 InCode, FString InMessage, const TCHAR* Reason, const FString& Field = FString())
        : Code(InCode), Message(MoveTemp(InMessage)), Data(MakeShared<FJsonObject>())
    {
        Data->SetStringField(TEXT("reason"), Reason);
        if (!Field.IsEmpty()) { Data->SetStringField(TEXT("field"), Field); }
    }
};

/** What an RPC handler returns: the `result` object, or an error. Converts from either, so a
 *  handler returns its result object or its FRsRpcError as it is. */
struct FRsRpcReply
{
    TSharedPtr<FJsonObject> Result;
    TOptional<FRsRpcError> Error;

    FRsRpcReply(TSharedPtr<FJsonObject> InResult) : Result(MoveTemp(InResult)) {}
    FRsRpcReply(const TSharedRef<FJsonObject>& InResult) : Result(InResult) {}
    FRsRpcReply(FRsRpcError InError) : Error(MoveTemp(InError)) {}
};

/**
 * USensorApiSubsystem
 *
 * UWorldSubsystem that hosts the RS HTTP+JSON-RPC API. Created per UWorld;
 * binds a route at world begin play; unbinds at deinit.
 */
UCLASS(Config = Engine)
class REALISTICSENSORS_API USensorApiSubsystem : public UWorldSubsystem
{
    GENERATED_BODY()

public:
    USensorApiSubsystem();

    // ------------------------------------------------------------------------
    // UWorldSubsystem
    // ------------------------------------------------------------------------

    virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;
    virtual void OnWorldBeginPlay(UWorld& InWorld) override;

    /** Load the schema the dispatcher checks every call's params against (testbed 2.1d D1).
     *  Initialize loads FRsJsonSchema::DefaultPath(). A file that is missing, does not parse, uses
     *  a keyword the checker does not implement, or carries another `version` than SchemaVersion
     *  leaves the subsystem WITHOUT a schema, said at Error: it then does not listen
     *  (StartListening) and dispatches nothing (ResolveCall) — the server never runs unchecked.
     *  Public for RealisticSensorsTests.
     *  @param Path  The schema file.
     *  @return True when it loaded. */
    bool LoadSchema(const FString& Path);

    /** Bind POST /rpc and start the listener — what OnWorldBeginPlay does when bEnableHttpServer.
     *  Refused, with an Error and no listener, when no schema is loaded, or when the effective bind is
     *  not loopback and ApiToken is empty (MayListen). Public for RealisticSensorsTests.
     *  @return True when the route is bound. */
    bool StartListening();

    // ------------------------------------------------------------------------
    // Settings
    // ------------------------------------------------------------------------

    /** Disable the HTTP server entirely. For editor-only / sequencer-driven
     *  users who never want a network face. Set in the project's
     *  DefaultEngine.ini under [/Script/RealisticSensors.SensorApiSubsystem]. */
    UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|API")
    bool bEnableHttpServer = true;

    /** Port to bind. Default 8991. Config-settable (same ini section). */
    UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|API",
        meta = (ClampMin = "1024", ClampMax = "65535"))
    int32 HttpPort = 8991;

    /** Bind address for the RPC listener. Default ``"localhost"`` (loopback
     *  only). Set to ``"any"`` to expose /rpc on all interfaces — required
     *  when driving RS from WSL or a remote host — and set ApiToken with it: a
     *  listener other machines can reach does not start without a token
     *  (MayListen). A `[HTTPServer.Listeners]` ListenerOverrides entry for
     *  HttpPort, when the project or the command line has one, wins over this
     *  setting (EffectiveBindAddress). On ANY bind, a request from a browser is
     *  refused (ClassifyRequestHeaders; the file header's SECURITY note). */
    UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|API")
    FString HttpBindAddress = TEXT("localhost");

    /** Optional shared secret. When non-empty, every /rpc request must carry
     *  ``Authorization: Bearer <ApiToken>`` or it is rejected with HTTP 401.
     *  REQUIRED for a bind other machines can reach: without it StartListening
     *  refuses to listen (MayListen). Not a substitute for real auth on hostile
     *  networks. Same ini section as the other settings. */
    UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|API")
    FString ApiToken;

    /** The folders an RPC caller may write under (testbed 2.3; 1.5 review F11): start_recording's and
     *  attach_controller's output_path must resolve inside one of them (ResolveRpcOutputPath), and a
     *  relative one resolves under the FIRST. Empty (the default) = the project's Saved/ folder only. An
     *  entry may be absolute, or relative to the project folder. Blueprint and C++ callers of
     *  StartRecording are not confined. Set it in the ini section above, one `+OutputRoots=<folder>` line
     *  per folder, or on the command line: `-ini:Engine:[/Script/RealisticSensors.SensorApiSubsystem]:
     *  +OutputRoots=<folder>` (run_stage_headless.sh adds its own that way). */
    UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|API")
    TArray<FString> OutputRoots;

    /** Where the RPC listener for Port binds: what the engine's FHttpServerConfig::GetListenerConfig(Port)
     *  returns once StartListening has added its own ListenerOverrides entry. The FIRST entry of
     *  ListenerOverrides whose Port= is Port wins — a project's or the command line's, which StartListening
     *  never replaces — and its BindAddress= (when it has none, DefaultBindAddress, else "localhost"); with
     *  no entry for Port, HttpBindAddress, the entry StartListening adds. Parsed exactly as the engine
     *  parses it (HttpServerConfig.cpp). The startup log line and MayListen both use this address.
     *  Test: RealisticSensors.Api.Bind.EffectiveAddress.
     *  @param Port                The listener's port (HttpPort).
     *  @param HttpBindAddress     RS's setting: the BindAddress of the entry StartListening adds.
     *  @param ListenerOverrides   `[HTTPServer.Listeners]` ListenerOverrides as the engine ini holds it.
     *  @param DefaultBindAddress  `[HTTPServer.Listeners]` DefaultBindAddress, when the key is set.
     *  @return The bind address the listener gets ("any", "localhost", an IP, ...). */
    static FString EffectiveBindAddress(int32 Port, const FString& HttpBindAddress,
                                        const TArray<FString>& ListenerOverrides,
                                        const TOptional<FString>& DefaultBindAddress);

    /** Fail closed (testbed 2.3; 1.5 review F10): a listener other machines can reach needs a token.
     *  Loopback is "localhost" (any case), an IPv4 address in 127.0.0.0/8, or "::1"; anything else —
     *  "any", "0.0.0.0", a LAN address, an empty or unreadable address — is not.
     *  Test: RealisticSensors.Api.Bind.FailClosed.
     *  @param BindAddress  The effective bind address (EffectiveBindAddress).
     *  @param ApiToken     The configured token.
     *  @return True when the bind is loopback or ApiToken is not empty; false = StartListening refuses. */
    static bool MayListen(const FString& BindAddress, const FString& ApiToken);

    /** Confine an RPC caller's output folder to the output roots (testbed 2.3; 1.5 review F11). Refused,
     *  before anything is normalised: a UNC path (`\\host\share`, `//host/share`) or a device path
     *  (`\\.\`, `\\?\`) — any path that starts with two separators, either kind. Then a relative
     *  OutputPath is joined to the first root, `..` and `.` are collapsed, and the result must be one of
     *  the roots or under one (compared ignoring case on Windows), with every folder below that root a
     *  plain folder name (FSensorExportUtils::IsSafePathName: no spaces, no ':', no trailing '.', no
     *  device name — Windows drops a trailing '.' or ' ', so `.. ` would climb out). Nothing is created.
     *  Tests: RealisticSensors.Api.OutputRoots.Resolve, .RpcRefusals.
     *  @param OutputPath  The caller's output_path: relative, or absolute.
     *  @param Roots       The roots as configured (OutputRoots): absolute, or relative to the project
     *                     folder; a trailing separator is ignored; empty = the project's Saved/ only.
     *  @param OutPath     Set to the resolved absolute folder when allowed; emptied when refused.
     *  @param OutWhy      Emptied when allowed; else why it was refused, naming the roots.
     *  @return True when OutputPath resolves inside a root. */
    static bool ResolveRpcOutputPath(const FString& OutputPath, const TArray<FString>& Roots,
                                     FString& OutPath, FString& OutWhy);

    /** Which path rule a sensor-config write by RPC applies to Property (testbed 2.3 step 1 fix round: configure_sensor
     *  set `CommonSettings.OutputPath` to `\\host\share` and `Outputs.Subfolder` to `../../x`, around the output
     *  roots). Refused: FSensorCommonSettings::OutputPath, and an FFilePath or FDirectoryPath property, an array of
     *  them, or a member of one. Subfolder: a property named Subfolder or MetadataSubfolder. ApplyJsonConfig asks it of
     *  every property a config key or a value inside it reaches. Test: RealisticSensors.Api.ConfigPaths.EveryPathPropertyHandled
     *  holds every path-named string property of every sensor class to it or to an allow-list.
     *  @param Property  The property a config value is written to.
     *  @return The rule; None for a null Property. */
    static ERsRpcPathRule RpcPathRule(const FProperty* Property);

    /** True when Value may be written to a Subfolder-rule property by RPC: empty (that output writes nothing), or plain
     *  folder names joined by '/' or '\', each one FSensorExportUtils::IsSafePathName — so no '.' or '..', no empty
     *  name (a leading separator, a UNC or a doubled one), no ':' (a drive), no spaces or device names. The sensor
     *  joins it onto its own folder unchecked (BuildExportFilePath). Test: RealisticSensors.Api.ConfigPaths.RpcRefusals.
     *  @param Value  The folder the caller asks for.
     *  @return True when it stays below the sensor's folder. */
    static bool IsRpcSubfolder(const FString& Value);

    /** True when the request satisfies ApiToken (or no token is configured): an Authorization header
     *  "Bearer <ApiToken>", the scheme word in any case, the token exactly (case-sensitive, compared in
     *  constant time). Public for RealisticSensorsTests (Api.Auth.BearerToken).
     *  @param Request  The HTTP request; every value of every Authorization header is tried.
     *  @return True when no ApiToken is set or one header value matches; false otherwise. */
    bool IsAuthorized(const FHttpServerRequest& Request) const;

    /** The header gate HandleRpcRequest applies first, as a pure function of the request's
     *  headers (names matched ignoring case; the engine's HTTP server lower-cases them):
     *  BrowserOrigin when an `Origin` header is present, whatever its value; else ContentType
     *  unless every Content-Type value is the media type application/json (parameters such as
     *  `; charset=utf-8` allowed, case ignored) — a missing Content-Type is refused too:
     *  rs_client always sends one, and accepting its absence would accept a hand-built request
     *  for no client's benefit. Test: RealisticSensors.Api.Http.BrowserRequestsRefused.
     *  @param Headers  The request's headers: name to its values.
     *  @return None when the request may go on; BrowserOrigin or ContentType for the first
     *          refusal found (an Origin header wins over a bad Content-Type). */
    static ERsRpcHeaderRefusal ClassifyRequestHeaders(const TMap<FString, TArray<FString>>& Headers);

    /** Allow the exec_console_command RPC — the whole console, with no allow-list. Off by
     *  default (testbed 2.1d C1): nothing RS runs needs it, and the staircase runs with it off.
     *  Even when true, exec is refused unless ApiToken is set, on any bind — see
     *  IsConsoleExecAllowed. Turn it on in a LOCAL config, never a committed one. */
    UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|API")
    bool bEnableConsoleExec = false;

    /** Policy: exec allowed iff bEnableConsoleExec AND a non-empty ApiToken (no loopback exemption);
     *  refused with -32013 exec_disabled. Test: RealisticSensors.Api.ExecGate.Policy.
     *  @return True when bEnableConsoleExec is set and ApiToken is not empty. */
    bool IsConsoleExecAllowed() const;

    // ------------------------------------------------------------------------
    // RPC method registration (used by M3.2 to plug in handlers)
    // ------------------------------------------------------------------------

    /** Signature of a JSON-RPC method handler.
     *
     *  Implementations receive the parsed `params` JSON object — never null: absent or null params
     *  arrive as an empty object (HandleRpcRequest, InvokeMethod) — and
     *  return the `result` object on success, or an FRsRpcError, which the dispatcher sends as
     *  the JSON-RPC error envelope, its `data` included. */
    using FRpcHandler = TFunction<FRsRpcReply(const TSharedPtr<FJsonObject>& Params)>;

    /** Register a JSON-RPC method. Must be called before the route binds — the M3.2 RPC handlers
     *  register from Initialize(). Re-registration of the same name overwrites the previous one
     *  (last wins). What params it accepts is the schema's to say: the method's `params` schema,
     *  which the dispatcher checks every call against, unknown keys included (every method's params
     *  are additionalProperties: false). A method the schema does not declare dispatches nothing.
     *  Names are matched WITH case, as JSON-RPC's are, here and in the schema lookup
     *  (FRsJsonSchema::HasMethod): "Start_Recording" is an unknown method (-32601
     *  method_not_found), not start_recording (owner, testbed 2.1i). Test:
     *  RealisticSensors.Api.Dispatch.MethodNamesMatchCase.
     *  @param MethodName  The JSON-RPC method name, matched with case; a name that differs from a
     *                     registered one only in case is another method.
     *  @param Handler     The handler the dispatcher calls for it. */
    void RegisterMethod(const FString& MethodName, FRpcHandler Handler);

    /** Get the count of registered methods (mainly for tests).
     *  @return The number of registered method names, distinct with case. */
    int32 GetRegisteredMethodCount() const { return Methods.Num(); }

    /** Invoke a registered method directly, bypassing HTTP and the JSON-RPC envelope — the
     *  same dispatch HandleRpcRequest runs, the schema check of the params included.
     *  Public for RealisticSensorsTests: a handler's REFUSAL is behaviour, and a fence
     *  that re-implements the predicate instead of calling the handler proves nothing
     *  about the handler (mind: a green check is a claim about the check). Returns the
     *  handler's result, or an invalid pointer with OutErrorCode/OutErrorMessage set —
     *  -32601 when no such method is registered, -32602 when the schema refuses Params, -32603
     *  when there is no schema for the method (the handler is not called in any of these). A
     *  handler that returns neither a result nor an error is -32603 no_result, as HandleRpcRequest
     *  answers it.
     *  @param MethodName       The registered method to call.
     *  @param Params           Its params; nullptr is taken as an empty object.
     *  @param OutErrorCode     Set to 0 on success; else the error code: one of the three above,
     *                          the handler's own, -32603 when the handler gave no result, or -32603
     *                          when an editor build's reply check replaced the reply.
     *  @param OutErrorMessage  Emptied on success; else the error's message.
     *  @return The handler's result object; nullptr on any error. */
    TSharedPtr<FJsonObject> InvokeMethod(const FString& MethodName,
                                         const TSharedPtr<FJsonObject>& Params,
                                         int32& OutErrorCode, FString& OutErrorMessage);

    /** Contract version — MUST equal Schema/rs_api.schema.json "version"
     *  (enforced by rs_client tests/test_schema_contract.py). Bump on any
     *  method/param/error-code change. */
    static constexpr const TCHAR* SchemaVersion = TEXT("2026-11-30.2");

    /** Sorted names of every registered RPC method (for describe).
     *  @return The names, in ascending order compared with case (by character code: upper case
     *          before lower). */
    TArray<FString> GetRegisteredMethodNames() const;

    /** Decode an HTTP request body as UTF-8 text. Static + public so the
     *  RealisticSensorsTests module can unit-test the decode directly.
     *  @param Body  The raw body bytes, read as UTF-8 for exactly their length (no terminator
     *               needed).
     *  @return The decoded text; empty for an empty body. */
    static FString DecodeRequestBody(const TArray<uint8>& Body);

    /** The /rpc route handler: header gate (ClassifyRequestHeaders), auth, body decode, envelope
     *  checks, dispatch (ResolveCall), reply.
     *  Public for RealisticSensorsTests, so the dispatch refusals are fenced on the HTTP path —
     *  envelope handling, notifications included — and not only through InvokeMethod.
     *  @param Request     The HTTP request.
     *  @param OnComplete  Called once with the response: 403 for an Origin header, 415 for a bad
     *                     Content-Type, 401 when IsAuthorized fails, 204 with no body for a
     *                     notification the handler ran, and otherwise 200 with the JSON-RPC
     *                     result or error envelope.
     *  @return Always true: every request is answered through OnComplete. */
    bool HandleRpcRequest(const FHttpServerRequest& Request,
                          const FHttpResultCallback& OnComplete);

protected:

    // FHttpResultCallback is TFunction<void(TUniquePtr<FHttpServerResponse>&&)>;
    // we pass it by value into helpers so the call site has a non-const TFunction
    // to invoke, avoiding const-correctness friction at the operator() boundary.
    // RequestId is the request's `id` JSON value, echoed VERBATIM per JSON-RPC
    // 2.0 (string, number, or null); pass nullptr for pre-parse failures → id:null.
    /** Build a JSON-RPC error response envelope — code, message, and `data` when the error
     *  carries one — and pass to OnComplete. */
    static void RespondJsonRpcError(const TSharedPtr<FJsonValue>& RequestId, const FRsRpcError& Error,
                                    FHttpResultCallback OnComplete);

    /** Build a JSON-RPC result response envelope and pass to OnComplete. */
    static void RespondJsonRpcResult(const TSharedPtr<FJsonValue>& RequestId,
                                     const TSharedPtr<FJsonObject>& Result,
                                     FHttpResultCallback OnComplete);

private:
    TSharedPtr<IHttpRouter> HttpRouter;
    FHttpRouteHandle RpcRouteHandle;

    /** The dispatch-level checks, shared by HandleRpcRequest and InvokeMethod so the two
     *  cannot drift, and the ONLY way to a handler: the registered handler, or null with OutError
     *  set (-32601 unknown method, -32603 schema_unavailable, -32602 a params key the method
     *  does not declare or a value its params schema refuses). */
    const FRpcHandler* ResolveCall(const FString& MethodName, const TSharedPtr<FJsonObject>& Params,
                                  FRsRpcError& OutError) const;

    /** The reply check (testbed 2.1d D2; ADR-0044), run on every handler's reply by HandleRpcRequest
     *  and InvokeMethod alike: a success reply against the method's `returns` schema, an error's data
     *  against definitions.error_data. A mismatch is an Error naming the method and the field; in an
     *  editor build (WITH_EDITOR) the reply is replaced by -32603 data {reason: "reply_schema", field:
     *  its path in the reply, "result.<...>" / "error.data.<...>"}; a packaged non-shipping build sends
     *  it unchanged; a shipping build does not check. */
    void CheckReply(const FString& MethodName, FRsRpcReply& Reply) const;

    /** RPC method dispatch table, keyed with case. Populated by RegisterMethod from Initialize(). */
    TMap<FString, FRpcHandler, FDefaultSetAllocator, FLocKeyMapFuncs<FRpcHandler>> Methods;

    /** The loaded schema (LoadSchema); null when it failed to load. */
    TSharedPtr<const FRsJsonSchema> Schema;

    /** Header refusals already logged at Warning, one bit per ERsRpcHeaderRefusal: each reason
     *  is said once per world, however often a page retries. */
    uint8 LoggedHeaderRefusals = 0;
};
