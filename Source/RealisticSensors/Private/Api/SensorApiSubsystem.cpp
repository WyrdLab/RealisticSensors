// SensorApiSubsystem.cpp
#include "Api/SensorApiSubsystem.h"
#include "Core/RsJson.h"   // RS::Json::Serialize — every RS JSON writer goes through it

#include "Api/RsJsonSchema.h"
#include "Api/SensorApiReasons.h"
#include "Core/SensorCoreTypes.h"     // FSensorCommonSettings: RpcPathRule
#include "Core/SensorExportUtils.h"   // IsSafePathName: ResolveRpcOutputPath, IsRpcSubfolder

#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "HttpPath.h"
#include "HttpResultCallback.h"
#include "HttpServerModule.h"
#include "HttpServerRequest.h"
#include "HttpServerResponse.h"
#include "IHttpRouter.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"   // TSOnConfigSectionsChanged: the engine re-reads [HTTPServer.Listeners]
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

DEFINE_LOG_CATEGORY_STATIC(LogRsApi, Log, All);

// Implemented in SensorApiHandlers.cpp.
namespace RsApiHandlers { void RegisterAll(USensorApiSubsystem& Sub); }

namespace
{
    // JSON-RPC 2.0 standard error codes (and RS-specific reserved range
    // -32000..-32099 documented in rs_api.schema.json).
    constexpr int32 RpcErr_ParseError      = -32700;
    constexpr int32 RpcErr_InvalidRequest  = -32600;
    constexpr int32 RpcErr_MethodNotFound  = -32601;
    constexpr int32 RpcErr_InvalidParams   = -32602;
    constexpr int32 RpcErr_InternalError   = -32603;

    // LAN memory-DoS seatbelt (review C++ finding 17): the engine's read path
    // enforces no maximum, so a single huge POST allocates unbounded memory.
    // 1 MiB is orders of magnitude above any legitimate rs_client request.
    constexpr int32 MaxRpcBodyBytes = 1 * 1024 * 1024;

    /** A handler's reply with neither a result nor an error: the same -32603 no_result on both
     *  dispatch paths (HandleRpcRequest, InvokeMethod). Test:
     *  RealisticSensors.Api.Dispatch.InvokeNoResultIsAnError. */
    FRsRpcError NoResultError()
    {
        return FRsRpcError(RpcErr_InternalError, TEXT("Handler returned no result"), RsReason::NoResult);
    }

    /** Serialize a TSharedPtr<FJsonObject> to UTF-8 bytes for the HTTP body. */
    TArray<uint8> JsonObjectToBytes(const TSharedPtr<FJsonObject>& Obj)
    {
        const FString OutString = RS::Json::Serialize(Obj.ToSharedRef());   // a non-finite number is null
        FTCHARToUTF8 Conv(*OutString);
        TArray<uint8> Bytes;
        Bytes.Append(reinterpret_cast<const uint8*>(Conv.Get()), Conv.Length());
        return Bytes;
    }

    /** The envelope's `error` member: code, message, and `data` when the error carries one. */
    TSharedPtr<FJsonObject> MakeErrorObject(const FRsRpcError& Error)
    {
        TSharedPtr<FJsonObject> ErrObj = MakeShared<FJsonObject>();
        ErrObj->SetNumberField(TEXT("code"), Error.Code);
        ErrObj->SetStringField(TEXT("message"), Error.Message);
        if (Error.Data.IsValid()) { ErrObj->SetObjectField(TEXT("data"), Error.Data); }
        return ErrObj;
    }

    /** Build a minimal JSON-RPC 2.0 envelope. Caller fills in either Result or
     *  Error before serializing. */
    TSharedPtr<FJsonObject> MakeEnvelope(const TSharedPtr<FJsonValue>& RequestId)
    {
        TSharedPtr<FJsonObject> Env = MakeShared<FJsonObject>();
        Env->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
        // Echo the request id VERBATIM (string, number, or null) per JSON-RPC 2.0.
        // Numbers pass through as doubles -- exact for |id| < 2^53.
        Env->SetField(TEXT("id"), RequestId.IsValid()
            ? RequestId : TSharedPtr<FJsonValue>(MakeShared<FJsonValueNull>()));
        return Env;
    }

    /** One ListenerOverrides entry as FHttpServerConfig::GetListenerConfig reads it: trimmed, the
     *  parentheses dropped (HttpServerConfig.cpp). */
    FString ListenerOverrideText(FString Entry)
    {
        Entry.TrimStartAndEndInline();
        Entry.ReplaceInline(TEXT("("), TEXT(""));
        Entry.ReplaceInline(TEXT(")"), TEXT(""));
        return Entry;
    }

    /** The index of the entry GetListenerConfig(Port) applies: the FIRST whose Port= parses and is Port.
     *  @return Its index in Overrides, or INDEX_NONE. */
    int32 FindListenerOverride(const TArray<FString>& Overrides, int32 Port)
    {
        for (int32 i = 0; i < Overrides.Num(); ++i)
        {
            uint32 ConfiguredPort = 0;
            if (FParse::Value(*ListenerOverrideText(Overrides[i]), TEXT("Port="), ConfiguredPort)
                && ConfiguredPort == static_cast<uint32>(Port))
            {
                return i;
            }
        }
        return INDEX_NONE;
    }

    /** The entry StartListening adds when the port has none. */
    FString MakeListenerOverride(int32 Port, const FString& BindAddress)
    {
        return FString::Printf(TEXT("(Port=%d, BindAddress=%s)"), Port, *BindAddress);
    }

    /** True for a dotted IPv4 address in 127.0.0.0/8: four decimal parts of 0-255, the first 127. */
    bool IsIPv4Loopback(const FString& Address)
    {
        TArray<FString> Parts;
        Address.ParseIntoArray(Parts, TEXT("."), /*CullEmpty*/ false);
        if (Parts.Num() != 4) { return false; }
        for (const FString& Part : Parts)
        {
            if (Part.IsEmpty() || Part.Len() > 3 || !Part.IsNumeric() || Part.Contains(TEXT("-"))
                || Part.Contains(TEXT(".")) || FCString::Atoi(*Part) > 255)
            {
                return false;
            }
        }
        return Parts[0] == TEXT("127");
    }
}

USensorApiSubsystem::USensorApiSubsystem() = default;

bool USensorApiSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
    // Only create for proper game/PIE worlds, not for editor preview / inactive
    // worlds where binding a port would either fail or fight the editor session.
    if (UWorld* World = Cast<UWorld>(Outer))
    {
        return World->IsGameWorld();
    }
    return false;
}

void USensorApiSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    Super::Initialize(Collection);
    // Register the RPC handlers declared in rs_api.schema.json (see RegisterAll), and load that
    // schema: every call's params are checked against it before its handler runs.
    RsApiHandlers::RegisterAll(*this);
    LoadSchema(FRsJsonSchema::DefaultPath());
}

bool USensorApiSubsystem::LoadSchema(const FString& Path)
{
    Schema.Reset();
    FString Why;
    TSharedPtr<const FRsJsonSchema> Loaded = FRsJsonSchema::LoadFile(Path, Why);
    if (Loaded.IsValid() && Loaded->GetVersion() != SchemaVersion)
    {
        // A staged schema from another build would check params against another contract (ADR-0044:
        // the version is checked at load; the schema is the contract).
        Why = FString::Printf(TEXT("%s: version '%s', but this server is built for '%s'"),
            *Path, *Loaded->GetVersion(), SchemaVersion);
        Loaded.Reset();
    }
    if (!Loaded.IsValid())
    {
        UE_LOG(LogRsApi, Error,
            TEXT("SensorApiSubsystem: cannot load the RPC schema (%s). The RPC server will not start: it never runs "
                 "without checking params."), *Why);
        return false;
    }
    Schema = MoveTemp(Loaded);
    UE_LOG(LogRsApi, Log, TEXT("SensorApiSubsystem: RPC schema %s loaded from %s"), *Schema->GetVersion(), *Path);
    return true;
}

void USensorApiSubsystem::Deinitialize()
{
    if (HttpRouter.IsValid() && RpcRouteHandle.IsValid())
    {
        HttpRouter->UnbindRoute(RpcRouteHandle);
        RpcRouteHandle.Reset();
    }
    HttpRouter.Reset();
    Methods.Empty();
    Schema.Reset();
    Super::Deinitialize();
}

void USensorApiSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
    Super::OnWorldBeginPlay(InWorld);

    if (!bEnableHttpServer)
    {
        UE_LOG(LogRsApi, Log,
            TEXT("SensorApiSubsystem: bEnableHttpServer=false; skipping listener."));
        return;
    }
    StartListening();
}

bool USensorApiSubsystem::StartListening()
{
    if (!Schema.IsValid())
    {
        UE_LOG(LogRsApi, Error,
            TEXT("SensorApiSubsystem: no RPC schema loaded (the Error above says why); not listening on port %d."),
            HttpPort);
        return false;
    }

    // The listener binds what FHttpServerConfig::GetListenerConfig(HttpPort) returns. RS adds a per-port
    // ListenerOverrides entry for HttpBindAddress — in C++ here rather than in a plugin ini, which sidesteps
    // plugin-config-merge quirks; the GConfig array is exactly what GetListenerConfig reads — unless the
    // project or the command line already has one for this port, which then wins. The bind is computed
    // ONCE, from those same inputs (EffectiveBindAddress), before anything is set up, and both the fail-closed
    // rule and the log line below use it (testbed 2.3; 1.5 review F10, F12, F23: the log line and the old exec
    // gate each read the bind their own way, and could disagree with the listener).
    static const TCHAR* ListenersSection = TEXT("HTTPServer.Listeners");
    TArray<FString> Overrides;
    GConfig->GetArray(ListenersSection, TEXT("ListenerOverrides"), Overrides, GEngineIni);
    TOptional<FString> DefaultBindAddress;
    {
        FString Default;
        if (GConfig->GetString(ListenersSection, TEXT("DefaultBindAddress"), Default, GEngineIni))
        {
            DefaultBindAddress = MoveTemp(Default);
        }
    }
    const FString BindAddress = EffectiveBindAddress(HttpPort, HttpBindAddress, Overrides, DefaultBindAddress);
    if (!MayListen(BindAddress, ApiToken))
    {
        UE_LOG(LogRsApi, Error,
            TEXT("SensorApiSubsystem: NOT listening on port %d: the bind address is '%s', which other machines can "
                 "reach, and no ApiToken is set — /rpc would answer anyone unauthenticated. Set ApiToken in "
                 "[/Script/RealisticSensors.SensorApiSubsystem] (or with -ini:Engine:[/Script/RealisticSensors."
                 "SensorApiSubsystem]:ApiToken=<token>), or bind loopback (HttpBindAddress=localhost, and no "
                 "[HTTPServer.Listeners] ListenerOverrides entry for the port that says otherwise)."),
            HttpPort, *BindAddress);
        return false;
    }
    if (FindListenerOverride(Overrides, HttpPort) == INDEX_NONE)
    {
        Overrides.Add(MakeListenerOverride(HttpPort, HttpBindAddress));
        GConfig->SetArray(ListenersSection, TEXT("ListenerOverrides"), Overrides, GEngineIni);
    }
    // The engine reads [HTTPServer.Listeners] into a cache at its first listener and re-reads it only when
    // TSOnConfigSectionsChanged names the section (HttpServerConfig.cpp, GetListenerConfig); SetArray does not. So once
    // any listener had started — another plugin's can — RS's entry was never read, and the listener bound the engine
    // default while RS judged and logged BindAddress (testbed 2.3 step 1 fix round). Said always: whoever changed the
    // section last may not have said so either. Test: RealisticSensors.Api.Bind.EngineReadsTheOverride.
    // NOTE: a listener another plugin started on HttpPort ITSELF before this keeps the bind it got then (GetHttpRouter
    // returns its router), and RS cannot read that bind: FHttpServerConfig and the engine's listener are private to the
    // HTTPServer module, not exported, so the engine's own GetListenerConfig(HttpPort) cannot be compared here.
    FCoreDelegates::TSOnConfigSectionsChanged().Broadcast(GEngineIni, TSet<FString>{ FString(ListenersSection) });

    HttpRouter = FHttpServerModule::Get().GetHttpRouter(static_cast<uint32>(HttpPort));
    if (!HttpRouter.IsValid())
    {
        UE_LOG(LogRsApi, Error,
            TEXT("SensorApiSubsystem: GetHttpRouter(%d) failed; API unavailable."),
            HttpPort);
        return false;
    }

    // Use CreateLambda + a weak object ptr instead of CreateUObject so the
    // delegate doesn't extend our lifetime. UE 5.7's CreateUObject also wants
    // a TObjectPtr explicitly; the lambda sidesteps that quirk.
    TWeakObjectPtr<USensorApiSubsystem> WeakSelf(this);
    RpcRouteHandle = HttpRouter->BindRoute(
        FHttpPath(TEXT("/rpc")),
        EHttpServerRequestVerbs::VERB_POST,
        FHttpRequestHandler::CreateLambda(
            [WeakSelf](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
            {
                if (USensorApiSubsystem* Self = WeakSelf.Get())
                {
                    return Self->HandleRpcRequest(Request, OnComplete);
                }
                // Subsystem was torn down between BindRoute and a request landing.
                // Return false so HTTPServer treats the route as unhandled.
                return false;
            }));

    if (!RpcRouteHandle.IsValid())
    {
        UE_LOG(LogRsApi, Error,
            TEXT("SensorApiSubsystem: BindRoute(POST /rpc) failed; port %d may be in use."),
            HttpPort);
        HttpRouter.Reset();
        return false;
    }

    FHttpServerModule::Get().StartAllListeners();

    UE_LOG(LogRsApi, Log,
        TEXT("SensorApiSubsystem: listening on http://%s:%d/rpc (%d method(s) registered)"),
        *BindAddress, HttpPort, Methods.Num());
    return true;
}

FString USensorApiSubsystem::EffectiveBindAddress(int32 Port, const FString& HttpBindAddress,
                                                  const TArray<FString>& ListenerOverrides,
                                                  const TOptional<FString>& DefaultBindAddress)
{
    // GetListenerConfig: the engine default, then DefaultBindAddress when the key is set (even empty), then
    // the port's entry's BindAddress= when it has one. With no entry for the port, the one StartListening adds.
    FString Bind = DefaultBindAddress.IsSet() ? DefaultBindAddress.GetValue() : FString(TEXT("localhost"));
    const int32 Index = FindListenerOverride(ListenerOverrides, Port);
    const FString Entry = Index != INDEX_NONE ? ListenerOverrides[Index] : MakeListenerOverride(Port, HttpBindAddress);
    FParse::Value(*ListenerOverrideText(Entry), TEXT("BindAddress="), Bind);
    return Bind;
}

bool USensorApiSubsystem::MayListen(const FString& BindAddress, const FString& ApiToken)
{
    const bool bLoopback = BindAddress.Equals(TEXT("localhost"), ESearchCase::IgnoreCase)
        || BindAddress == TEXT("::1") || IsIPv4Loopback(BindAddress);
    return bLoopback || !ApiToken.IsEmpty();
}

bool USensorApiSubsystem::ResolveRpcOutputPath(const FString& OutputPath, const TArray<FString>& Roots,
                                               FString& OutPath, FString& OutWhy)
{
    OutPath.Reset();
    OutWhy.Reset();
    auto IsSeparator = [](TCHAR C) { return C == TEXT('/') || C == TEXT('\\'); };

    // The roots: absolute, no trailing separator; empty = the project's Saved/ folder.
    TArray<FString> Folders;
    for (const FString& Root : Roots)
    {
        FString Folder = Root.TrimStartAndEnd();
        if (Folder.IsEmpty()) { continue; }
        if (FPaths::IsRelative(Folder)) { Folder = FPaths::Combine(FPaths::ProjectDir(), Folder); }
        Folder = FPaths::ConvertRelativePathToFull(Folder);
        FPaths::NormalizeDirectoryName(Folder);
        Folders.Add(MoveTemp(Folder));
    }
    if (Folders.IsEmpty())
    {
        FString Saved = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir());
        FPaths::NormalizeDirectoryName(Saved);
        Folders.Add(MoveTemp(Saved));
    }
    const FString RootList = FString::Join(Folders, TEXT("', '"));

    // UNC (\\host\share, //host/share) and device (\\.\, \\?\) paths, before anything normalises them: on
    // Windows a write to \\host\share can authenticate to that host as the user (1.5 review F11, inferred).
    if (OutputPath.Len() >= 2 && IsSeparator(OutputPath[0]) && IsSeparator(OutputPath[1]))
    {
        OutWhy = FString::Printf(TEXT("'%s' is a UNC or device path (it starts with two separators); an RPC caller "
                                      "writes only under the output roots ('%s')"), *OutputPath, *RootList);
        return false;
    }

    FString Path = FPaths::IsRelative(OutputPath) ? FPaths::Combine(Folders[0], OutputPath) : OutputPath;
    Path = FPaths::ConvertRelativePathToFull(Path);   // collapses '..' and '.'
    FPaths::NormalizeDirectoryName(Path);
    for (const FString& Folder : Folders)
    {
        if (!FPaths::IsUnderDirectory(Path, Folder)) { continue; }
        // Every folder below the root is one plain folder name: Windows drops a trailing '.' or ' ' (so
        // '.. ' would climb out after the check), ':' names a stream, CON a device, and a '..' that could
        // not be collapsed stays as it was.
        TArray<FString> Below;
        Path.Mid(Folder.Len()).ParseIntoArray(Below, TEXT("/"), /*CullEmpty*/ true);
        for (const FString& Name : Below)
        {
            if (!FSensorExportUtils::IsSafePathName(Name))
            {
                OutWhy = FString::Printf(TEXT("'%s' (resolved '%s') has a folder '%s' below the output root '%s' that "
                                              "is not one plain folder name (FSensorExportUtils::IsSafePathName: no "
                                              "spaces, ':', trailing '.' or device names)"),
                    *OutputPath, *Path, *Name, *Folder);
                return false;
            }
        }
        OutPath = MoveTemp(Path);
        return true;
    }
    OutWhy = FString::Printf(TEXT("'%s' resolves to '%s', which is not inside an output root ('%s'). Write under a "
                                  "root, or add one: [/Script/RealisticSensors.SensorApiSubsystem] +OutputRoots=<folder>"),
        *OutputPath, *Path, *RootList);
    return false;
}

ERsRpcPathRule USensorApiSubsystem::RpcPathRule(const FProperty* Property)
{
    if (!Property) { return ERsRpcPathRule::None; }
    // FFilePath / FDirectoryPath carry no module API macro, so they are named, not compared by StaticStruct().
    auto IsFileStruct = [](const UStruct* Struct)
    {
        if (!Struct) { return false; }
        const FString Name = Struct->GetPathName();
        return Name == TEXT("/Script/CoreUObject.FilePath") || Name == TEXT("/Script/CoreUObject.DirectoryPath");
    };
    const FProperty* Value = Property;
    if (const FArrayProperty* Array = CastField<FArrayProperty>(Property)) { Value = Array->Inner; }
    if (const FStructProperty* Struct = CastField<FStructProperty>(Value); Struct && IsFileStruct(Struct->Struct))
    {
        return ERsRpcPathRule::Refused;
    }
    if (IsFileStruct(Property->GetOwnerStruct()))
    {
        return ERsRpcPathRule::Refused;
    }
    static const FName OutputPathName(TEXT("OutputPath"));
    if (Property->GetFName() == OutputPathName && Property->GetOwnerStruct() == FSensorCommonSettings::StaticStruct())
    {
        return ERsRpcPathRule::Refused;
    }
    static const FName SubfolderName(TEXT("Subfolder"));
    static const FName MetadataSubfolderName(TEXT("MetadataSubfolder"));
    if (Property->GetFName() == SubfolderName || Property->GetFName() == MetadataSubfolderName)
    {
        return ERsRpcPathRule::Subfolder;
    }
    return ERsRpcPathRule::None;
}

bool USensorApiSubsystem::IsRpcSubfolder(const FString& Value)
{
    if (Value.IsEmpty()) { return true; }
    TArray<FString> Names;
    Value.Replace(TEXT("\\"), TEXT("/")).ParseIntoArray(Names, TEXT("/"), /*CullEmpty*/ false);
    for (const FString& Name : Names)
    {
        // IsSafePathName refuses "", "." and ".." (a trailing '.'), ':' and device names; said apart for the reader.
        if (Name.IsEmpty() || Name == TEXT(".") || Name == TEXT("..") || !FSensorExportUtils::IsSafePathName(Name))
        {
            return false;
        }
    }
    return true;
}

void USensorApiSubsystem::RegisterMethod(const FString& MethodName, FRpcHandler Handler)
{
    Methods.Add(MethodName, MoveTemp(Handler));
}

const USensorApiSubsystem::FRpcHandler* USensorApiSubsystem::ResolveCall(
    const FString& MethodName, const TSharedPtr<FJsonObject>& Params, FRsRpcError& OutError) const
{
    const FRpcHandler* Handler = Methods.Find(MethodName);
    if (!Handler)
    {
        OutError = FRsRpcError(RpcErr_MethodNotFound, FString::Printf(TEXT("Method '%s' not found"), *MethodName),
            RsReason::MethodNotFound);
        return nullptr;
    }
    // Never unchecked: with no schema, or none for this method, nothing dispatches. Over HTTP this
    // cannot happen (the server does not listen without a schema, and the contract test holds the
    // registry and the schema's methods equal); it guards InvokeMethod and a test's registry.
    if (!Schema.IsValid() || !Schema->HasMethod(MethodName))
    {
        OutError = FRsRpcError(RpcErr_InternalError,
            FString::Printf(TEXT("%s: the server has no schema for this method, so it cannot check the params (%s)"),
                *MethodName, Schema.IsValid() ? TEXT("the schema does not declare it") : TEXT("no schema loaded; the log says why")),
            RsReason::SchemaUnavailable);
        return nullptr;
    }

    // The schema check (testbed 2.1d D1): every value, before the handler — unknown keys (every
    // method's params are additionalProperties: false), its type, enum, bounds, required keys, array
    // sizes. A handler reads only values its method's params schema accepts. A stale `volume_label`
    // used to be ignored and set_weather retargeted the unbound volume; an undeclared key is a
    // caller bug, refused. Tests: RealisticSensors.Api.Dispatch.UnknownParamRefused,
    // RealisticSensors.Api.Schema.FallbacksRefused.
    FRsSchemaViolation Violation;
    if (!Schema->CheckParams(MethodName, Params, Violation))
    {
        OutError = FRsRpcError(RpcErr_InvalidParams, FString::Printf(TEXT("%s: %s"), *MethodName, *Violation.Message),
            Violation.Reason, Violation.Field);
        return nullptr;
    }
    return Handler;
}

void USensorApiSubsystem::CheckReply(const FString& MethodName, FRsRpcReply& Reply) const
{
    // NOTE: ADR-0044 — the server checks its own replies, and the build decides what a mismatch does,
    // at compile time:
    //   - editor binaries (WITH_EDITOR: the editor, `UnrealEditor.exe -game` as the stage runner
    //     launches it, UnrealEditor-Cmd automation): the reply is REPLACED by -32603 reply_schema, so
    //     every staircase stage, stage test and golden run fails on a reply the schema does not describe;
    //   - a packaged non-shipping build: the Error is logged and the reply is sent as it is — a missing
    //     line in the schema must not break a call that works for the consumer running it;
    //   - shipping: no check.
    // A success reply is held to the method's `returns`, an error's data to definitions.error_data.
    // Tests: RealisticSensors.Api.Schema.Reply.MismatchRefused, .EveryMethod.
#if !UE_BUILD_SHIPPING
    if (!Schema.IsValid() || !Schema->HasMethod(MethodName)) { return; }   // ResolveCall refused it first
    FRsSchemaViolation Violation;
    const bool bMatches = Reply.Error.IsSet()
        ? Schema->CheckErrorData(Reply.Error->Data, Violation)
        : Schema->CheckResult(MethodName, Reply.Result, Violation);
    if (bMatches) { return; }
    const FString Message = FString::Printf(TEXT("%s: the reply does not match the schema at '%s': %s"),
        *MethodName, *Violation.Field, *Violation.Message);
#if WITH_EDITOR
    UE_LOG(LogRsApi, Error, TEXT("SensorApiSubsystem: %s. In an editor build the reply is replaced by -32603 "
        "reply_schema: fix the reply or the schema's description of it (ADR-0044)."), *Message);
    Reply = FRsRpcReply(FRsRpcError(RpcErr_InternalError, Message, RsReason::ReplySchema, Violation.Field));
#else
    UE_LOG(LogRsApi, Error, TEXT("SensorApiSubsystem: %s. Sent as it is (a packaged build only logs this, "
        "ADR-0044)."), *Message);
#endif
#endif
}

TSharedPtr<FJsonObject> USensorApiSubsystem::InvokeMethod(const FString& MethodName,
                                                          const TSharedPtr<FJsonObject>& Params,
                                                          int32& OutErrorCode, FString& OutErrorMessage)
{
    OutErrorCode = 0;
    OutErrorMessage.Reset();

    // A handler always gets an object: null params are no keys, as on the HTTP path.
    const TSharedPtr<FJsonObject> Args = Params.IsValid() ? Params : MakeShared<FJsonObject>();
    FRsRpcError Error;
    const FRpcHandler* Handler = ResolveCall(MethodName, Args, Error);
    if (Handler)
    {
        FRsRpcReply Reply = (*Handler)(Args);
        CheckReply(MethodName, Reply);
        if (!Reply.Error.IsSet() && Reply.Result.IsValid()) { return Reply.Result; }
        Error = Reply.Error.IsSet() ? MoveTemp(Reply.Error.GetValue()) : NoResultError();
    }
    OutErrorCode = Error.Code;
    OutErrorMessage = Error.Message;
    return nullptr;
}

TArray<FString> USensorApiSubsystem::GetRegisteredMethodNames() const
{
    // NOT Methods.GetKeys: it collects the keys through a TSet<FString>, which ignores case and
    // would drop "PROBE" beside "probe".
    TArray<FString> Names;
    Names.Reserve(Methods.Num());
    for (const TPair<FString, FRpcHandler>& Method : Methods) { Names.Add(Method.Key); }
    Names.Sort([](const FString& A, const FString& B) { return A.Compare(B, ESearchCase::CaseSensitive) < 0; });
    return Names;
}

FString USensorApiSubsystem::DecodeRequestBody(const TArray<uint8>& Body)
{
    if (Body.Num() == 0)
    {
        return FString();
    }
    // Proper UTF-8 → TCHAR conversion. The previous byte-per-char widening
    // mangled multibyte sequences (review M6) and needed a null-terminator
    // copy; FUTF8ToTCHAR takes an explicit length, so neither issue exists.
    FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Body.GetData()), Body.Num());
    FString Out;
    Out.AppendChars(Conv.Get(), Conv.Length());
    return Out;
}

namespace
{
    /** Given == Expected, CASE-SENSITIVE, in a time that does not depend on where they first differ: every
     *  character is compared (a length mismatch returns at once; the length is not the secret). */
    bool TokenEqualsConstantTime(const TCHAR* Given, int32 GivenLen, const FString& Expected)
    {
        if (GivenLen != Expected.Len())
        {
            return false;
        }
        uint32 Diff = 0;
        for (int32 i = 0; i < GivenLen; ++i)
        {
            Diff |= static_cast<uint32>(Given[i]) ^ static_cast<uint32>(Expected[i]);
        }
        return Diff == 0;
    }
}

bool USensorApiSubsystem::IsAuthorized(const FHttpServerRequest& Request) const
{
    if (ApiToken.IsEmpty())
    {
        return true;
    }
    // "Bearer <ApiToken>". The scheme word matches ignoring case (RFC 7235 section 2.1: an auth scheme is
    // case-insensitive), the token exactly: FString's operator== IGNORES case, so `Value == "Bearer " +
    // ApiToken` accepted the token with any letter's case flipped (testbed 2.1d T4b review).
    static constexpr const TCHAR* Scheme = TEXT("Bearer ");
    const int32 SchemeLen = FCString::Strlen(Scheme);
    for (const TPair<FString, TArray<FString>>& Header : Request.Headers)
    {
        if (Header.Key.Equals(TEXT("Authorization"), ESearchCase::IgnoreCase))
        {
            for (const FString& Value : Header.Value)
            {
                if (Value.StartsWith(Scheme, ESearchCase::IgnoreCase)
                    && TokenEqualsConstantTime(*Value + SchemeLen, Value.Len() - SchemeLen, ApiToken))
                {
                    return true;
                }
            }
        }
    }
    return false;
}

ERsRpcHeaderRefusal USensorApiSubsystem::ClassifyRequestHeaders(const TMap<FString, TArray<FString>>& Headers)
{
    bool bJsonContentType = false;
    bool bOtherContentType = false;
    for (const TPair<FString, TArray<FString>>& Header : Headers)
    {
        if (Header.Key.Equals(TEXT("Origin"), ESearchCase::IgnoreCase))
        {
            return ERsRpcHeaderRefusal::BrowserOrigin;
        }
        if (Header.Key.Equals(TEXT("Content-Type"), ESearchCase::IgnoreCase))
        {
            for (const FString& Value : Header.Value)
            {
                // The media type is what precedes any parameter ("; charset=utf-8").
                FString MediaType = Value;
                int32 Semicolon = INDEX_NONE;
                if (MediaType.FindChar(TEXT(';'), Semicolon))
                {
                    MediaType.LeftInline(Semicolon);
                }
                MediaType.TrimStartAndEndInline();
                (MediaType.Equals(TEXT("application/json"), ESearchCase::IgnoreCase) ? bJsonContentType : bOtherContentType) = true;
            }
        }
    }
    return (bJsonContentType && !bOtherContentType) ? ERsRpcHeaderRefusal::None : ERsRpcHeaderRefusal::ContentType;
}

bool USensorApiSubsystem::IsConsoleExecAllowed() const
{
    // Testbed 2.1d C1: enabled in config AND a token, whatever the bind. The loopback exemption is
    // gone: it trusted the CONFIGURED address, which is not always the bound one.
    return bEnableConsoleExec && !ApiToken.IsEmpty();
}

bool USensorApiSubsystem::HandleRpcRequest(const FHttpServerRequest& Request,
                                           const FHttpResultCallback& OnComplete)
{
    // First, before the token is even looked at: refuse what a web page's request looks like.
    // A loopback bind stops other machines, not a browser on this one (the header's SECURITY note).
    if (const ERsRpcHeaderRefusal Refusal = ClassifyRequestHeaders(Request.Headers); Refusal != ERsRpcHeaderRefusal::None)
    {
        const bool bOrigin = Refusal == ERsRpcHeaderRefusal::BrowserOrigin;
        const TCHAR* Message = bOrigin
            ? TEXT("Forbidden: requests carrying an Origin header (sent by a web browser) are refused")
            : TEXT("Unsupported media type: /rpc requires Content-Type: application/json");
        const uint8 Bit = static_cast<uint8>(1u << static_cast<uint8>(Refusal));
        if (!(LoggedHeaderRefusals & Bit))
        {
            LoggedHeaderRefusals |= Bit;
            UE_LOG(LogRsApi, Warning,
                TEXT("SensorApiSubsystem: refused an /rpc request - %s. A web page open on this machine can reach a "
                     "loopback listener; clients such as rs_client send Content-Type: application/json and no Origin. "
                     "Further refusals for this reason are not logged."),
                Message);
        }
        TSharedPtr<FJsonObject> Env = MakeEnvelope(/*RequestId*/ nullptr);
        Env->SetObjectField(TEXT("error"), MakeErrorObject(FRsRpcError(RpcErr_InvalidRequest, Message,
            bOrigin ? RsReason::BrowserOrigin : RsReason::ContentType)));
        TUniquePtr<FHttpServerResponse> Response =
            FHttpServerResponse::Create(JsonObjectToBytes(Env), TEXT("application/json"));
        Response->Code = bOrigin ? EHttpServerResponseCodes::Forbidden            // 403
                                 : EHttpServerResponseCodes::UnsupportedMedia;    // 415
        OnComplete(MoveTemp(Response));
        return true;
    }

    if (!IsAuthorized(Request))
    {
        TSharedPtr<FJsonObject> Env = MakeEnvelope(/*RequestId*/ nullptr);
        Env->SetObjectField(TEXT("error"), MakeErrorObject(FRsRpcError(RpcErr_InvalidRequest,
            TEXT("Unauthorized: missing or wrong Authorization: Bearer token"), RsReason::Unauthorized)));
        TUniquePtr<FHttpServerResponse> Response =
            FHttpServerResponse::Create(JsonObjectToBytes(Env), TEXT("application/json"));
        Response->Code = EHttpServerResponseCodes::Denied;   // 401
        OnComplete(MoveTemp(Response));
        return true;
    }

    if (Request.Body.Num() > MaxRpcBodyBytes)
    {
        RespondJsonRpcError(/*RequestId*/ nullptr, FRsRpcError(RpcErr_InvalidRequest,
            FString::Printf(TEXT("Request body too large (%d bytes; max %d)"),
                Request.Body.Num(), MaxRpcBodyBytes), RsReason::BodyTooLarge),
            OnComplete);
        return true;
    }

    const FString RequestBody = DecodeRequestBody(Request.Body);

    TSharedPtr<FJsonObject> Envelope;
    TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(RequestBody);
    if (!FJsonSerializer::Deserialize(Reader, Envelope) || !Envelope.IsValid())
    {
        // Distinguish a batch request (top-level array -- unsupported, -32600)
        // from unparseable JSON (-32700).
        TSharedPtr<FJsonValue> AnyValue;
        TSharedRef<TJsonReader<>> Reader2 = TJsonReaderFactory<>::Create(RequestBody);
        if (FJsonSerializer::Deserialize(Reader2, AnyValue) && AnyValue.IsValid()
            && AnyValue->Type == EJson::Array)
        {
            RespondJsonRpcError(nullptr, FRsRpcError(RpcErr_InvalidRequest,
                TEXT("Batch requests are not supported; send one request per POST"), RsReason::BatchUnsupported), OnComplete);
            return true;
        }
        RespondJsonRpcError(nullptr, FRsRpcError(RpcErr_ParseError,
            TEXT("Request body is not valid JSON"), RsReason::ParseError), OnComplete);
        return true;
    }

    // Request id, echoed verbatim in the response (string, number, or null).
    // Absent id = JSON-RPC notification: execute but do not reply with a body.
    const TSharedPtr<FJsonValue> RequestId = Envelope->TryGetField(TEXT("id"));
    const bool bIsNotification = !RequestId.IsValid();

    // Validate JSON-RPC 2.0 envelope shape.
    FString JsonRpcVersion;
    Envelope->TryGetStringField(TEXT("jsonrpc"), JsonRpcVersion);
    if (JsonRpcVersion != TEXT("2.0"))
    {
        RespondJsonRpcError(RequestId, FRsRpcError(RpcErr_InvalidRequest,
            TEXT("Missing or invalid 'jsonrpc' field; expected \"2.0\""), RsReason::InvalidEnvelope, TEXT("jsonrpc")), OnComplete);
        return true;
    }

    FString MethodName;
    if (!Envelope->TryGetStringField(TEXT("method"), MethodName) || MethodName.IsEmpty())
    {
        RespondJsonRpcError(RequestId, FRsRpcError(RpcErr_InvalidRequest,
            TEXT("Missing or empty 'method' field"), RsReason::InvalidEnvelope, TEXT("method")), OnComplete);
        return true;
    }

    // params is optional: absent or null reaches the handler as an EMPTY object (no keys), never as
    // null, so no handler has to guard its reads (attach_sun_driver and clear_stage_authoring read
    // Params unguarded, and a null was a fatal check() in Development). Anything else that is not
    // an object — an array (JSON-RPC by-position params, which no RS method takes), a string, a
    // number — is refused: it used to reach the handler as null too, so a caller's params were
    // silently dropped. Its keys and values are checked against the method's params schema in
    // ResolveCall. Tests: RealisticSensors.Api.Dispatch.HttpPathRefusals, .AbsentParamsAreEmpty.
    TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
    bool bParamsNotObject = false;
    if (const TSharedPtr<FJsonValue> ParamsValue = Envelope->TryGetField(TEXT("params")))
    {
        if (ParamsValue->Type == EJson::Object) { Params = ParamsValue->AsObject(); }
        else if (ParamsValue->Type != EJson::Null) { bParamsNotObject = true; }
    }

    // Look up + dispatch. A dispatch refusal (unknown method, params the schema refuses) is answered
    // even for a notification: the handler never ran, and a silent 204 would read as success.
    FRsRpcError DispatchError;
    const FRpcHandler* Handler = nullptr;
    if (bParamsNotObject && Methods.Contains(MethodName))   // an unknown method stays -32601
    {
        // Before the schema check, which would read the missing object as no keys at all.
        DispatchError = FRsRpcError(RpcErr_InvalidParams,
            FString::Printf(TEXT("%s: params must be an object (or absent / null)"), *MethodName),
            RsReason::ParamsNotObject, TEXT("params"));
    }
    else
    {
        Handler = ResolveCall(MethodName, Params, DispatchError);
    }
    if (!Handler)
    {
        RespondJsonRpcError(RequestId, DispatchError, OnComplete);
        return true;
    }

    FRsRpcReply Reply = (*Handler)(Params);
    CheckReply(MethodName, Reply);

    if (bIsNotification)
    {
        // JSON-RPC 2.0: no response object for notifications. 204 keeps HTTP happy.
        TUniquePtr<FHttpServerResponse> Response =
            FHttpServerResponse::Create(FString(), TEXT("application/json"));
        Response->Code = EHttpServerResponseCodes::NoContent;
        OnComplete(MoveTemp(Response));
        return true;
    }

    if (Reply.Error.IsSet())
    {
        RespondJsonRpcError(RequestId, Reply.Error.GetValue(), OnComplete);
    }
    else if (Reply.Result.IsValid())
    {
        RespondJsonRpcResult(RequestId, Reply.Result, OnComplete);
    }
    else
    {
        RespondJsonRpcError(RequestId, NoResultError(), OnComplete);
    }
    return true;
}

void USensorApiSubsystem::RespondJsonRpcError(const TSharedPtr<FJsonValue>& RequestId, const FRsRpcError& Error,
                                              FHttpResultCallback OnComplete)
{
    TSharedPtr<FJsonObject> Env = MakeEnvelope(RequestId);
    Env->SetObjectField(TEXT("error"), MakeErrorObject(Error));

    TUniquePtr<FHttpServerResponse> Response =
        FHttpServerResponse::Create(JsonObjectToBytes(Env), TEXT("application/json"));
    // JSON-RPC over HTTP convention: errors still return 200 OK; the error
    // detail is in the body. Some servers use 4xx/5xx; staying with 200 keeps
    // clients simple and matches what most JSON-RPC tooling expects.
    Response->Code = EHttpServerResponseCodes::Ok;
    OnComplete(MoveTemp(Response));
}

void USensorApiSubsystem::RespondJsonRpcResult(const TSharedPtr<FJsonValue>& RequestId,
                                               const TSharedPtr<FJsonObject>& Result,
                                               FHttpResultCallback OnComplete)
{
    TSharedPtr<FJsonObject> Env = MakeEnvelope(RequestId);
    Env->SetObjectField(TEXT("result"),
        Result.IsValid() ? Result : MakeShared<FJsonObject>());

    TUniquePtr<FHttpServerResponse> Response =
        FHttpServerResponse::Create(JsonObjectToBytes(Env), TEXT("application/json"));
    Response->Code = EHttpServerResponseCodes::Ok;
    OnComplete(MoveTemp(Response));
}
