// ThermalEnvRunFile.cpp — the run file `-RSEnvironment=<path>` (RS ADR-0048 decision 8); see the header.
#include "Control/ThermalEnvRunFile.h"

#include "Control/ThermalEnvFormat.h"
#include "Control/ThermalWorldLog.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "HAL/PlatformMisc.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Slate/SceneViewport.h"   // FSceneViewport — UGameViewportClient::Viewport (Engine, no UnrealEd)

namespace RS::Thermal::EnvRunFile
{
namespace
{
    /** The switch's key, after its `-` or `/`. */
    const TCHAR* const SwitchKey = TEXT("RSEnvironment=");

    /** The process's run file: set once, by ReadCommandLine at module startup. */
    TOptional<FRunFile> GRunFile;

    /** The exit status a refused run file quits with. */
    constexpr uint8 FailureExitCode = 1;

    /** ADR-0048 decision 8: one Error, then the engine quits with a failure code.
     *  NOTE: a FORCED exit. On Windows a request that is not forced only posts WM_QUIT: the process then
     *  returns GuardedMain's own status, 0 (Launch.cpp:204, `return ErrorLevel` after the tick loop), so the
     *  code is lost. A forced one flushes the log and ends the process with the code
     *  (FWindowsPlatformMisc::RequestExitWithStatus, WindowsPlatformMisc.cpp:1474-1515, UE 5.8), as the
     *  shader compiler does when it cannot start its worker (ShaderCompiler.cpp:1794). Nothing is torn
     *  down: right at startup or at a game world's first begin-play that is wanted (a TempoROS node
     *  destroyed mid-run can hang the engine), and nothing of the user's is open. It is NEVER done in an
     *  editor process once a world is up (a PIE session ends instead, EndPlaySession): there it would
     *  throw away the editor's unsaved work. */
    void Quit(const FString& Message)
    {
        UE_LOG(LogThermalWorld, Error, TEXT("%s; the engine quits with exit code %d (RS ADR-0048 decision 8)"),
               *Message, FailureExitCode);
        FPlatformMisc::RequestExitWithStatus(/*Force=*/true, FailureExitCode, TEXT("RS -RSEnvironment"));
    }

    /** ADR-0048 decision 8's amendment: one Error, then the PIE session World is in ends; the editor stays.
     *  Ref: this is the PIE `exit` command's route, from the runtime module: ULocalPlayer::HandleExitCommand
     *  calls ViewportClient->CloseRequested(Viewport) (LocalPlayer.cpp:1336-1338, UE 5.8); the editor binds
     *  every PIE viewport's OnCloseRequested to UEditorEngine::OnViewportCloseRequested (PlayLevel.cpp:3095),
     *  which calls RequestEndPlayMap (PlayLevel.cpp:1948-1950): it queues the end of the session for the
     *  editor's next tick (bRequestEndPlayMapQueued, PlayLevel.cpp:1400-1404), so it is safe inside
     *  begin-play. The PIE viewport client and its viewport exist before the world begins play
     *  (PlayLevel.cpp:3088 and :3143-3158, before StartPlayInEditorGameInstance at :3200).
     *  NOTE: a PIE instance with no viewport (a dedicated server) cannot be ended this way; its Error
     *  says so, and it runs on with nothing applied. */
    void EndPlaySession(UWorld& World, const FString& Message)
    {
        UGameViewportClient* Client = World.GetGameViewport();
        FSceneViewport* Viewport = Client ? Client->Viewport : nullptr;
        UE_LOG(LogThermalWorld, Error, TEXT("%s; %s (RS ADR-0048 decision 8, amended: a PIE world ends its session, not the editor)"),
               *Message, Viewport ? TEXT("the PIE session ends")
                                  : TEXT("this PIE world has no viewport to close, so its session cannot be ended and runs on"));
        if (Viewport) { Client->CloseRequested(Viewport); }
    }
}

bool FindSwitch(const TCHAR* CommandLine, FString& OutGiven)
{
    // NOT FParse::Value: it matches the key inside a longer token (-XRSEnvironment=), and given an empty
    // value it skips the whitespace and takes the next switch as the path.
    const FString Line(CommandLine ? CommandLine : TEXT(""));
    const int32 KeyLen = FCString::Strlen(SwitchKey);
    for (int32 At = Line.Find(SwitchKey, ESearchCase::IgnoreCase); At != INDEX_NONE;
         At = Line.Find(SwitchKey, ESearchCase::IgnoreCase, ESearchDir::FromStart, At + 1))
    {
        // A token start: '-' or '/', at the line's start, after whitespace, or after the quote that opens
        // a quoted token (a launcher quotes a whole argument that holds a space: "-RSEnvironment=D:\a b.json").
        if (At < 1 || (Line[At - 1] != TEXT('-') && Line[At - 1] != TEXT('/'))) { continue; }
        const int32 Before = At - 2;
        const bool bQuotedToken = Before >= 0 && Line[Before] == TEXT('"')
            && (Before == 0 || FChar::IsWhitespace(Line[Before - 1]));
        if (Before >= 0 && !bQuotedToken && !FChar::IsWhitespace(Line[Before])) { continue; }

        int32 i = At + KeyLen;
        FString Value;
        if (bQuotedToken || (i < Line.Len() && Line[i] == TEXT('"')))
        {
            if (!bQuotedToken) { ++i; }   // -RSEnvironment="D:\a b.json"
            while (i < Line.Len() && Line[i] != TEXT('"')) { Value.AppendChar(Line[i++]); }
        }
        else
        {
            while (i < Line.Len() && !FChar::IsWhitespace(Line[i])) { Value.AppendChar(Line[i++]); }
        }
        OutGiven = Value;
        return true;
    }
    return false;
}

FString ResolvePath(const FString& Given)
{
    // A relative path is the project's, never the working directory's: a launcher (the stage runner,
    // a packaged build's shortcut) sets that, and one file must not mean two by who started the engine.
    const FString Path = FPaths::IsRelative(Given) ? FPaths::Combine(FPaths::ProjectDir(), Given) : Given;
    return FPaths::ConvertRelativePathToFull(Path);
}

bool Read(const FString& Given, FRunFile& Out, FString& OutProblem)
{
    Out = FRunFile();
    if (Given.IsEmpty())
    {
        OutProblem = TEXT("-RSEnvironment= names no file");
        return false;
    }
    Out.Path = ResolvePath(Given);
    if (!FPaths::FileExists(Out.Path))
    {
        OutProblem = FString::Printf(TEXT("run file '%s' (-RSEnvironment=%s; a relative path is the project "
                                          "directory's) does not exist"), *Out.Path, *Given);
        return false;
    }
    FString Text;
    if (!FFileHelper::LoadFileToString(Text, *Out.Path))
    {
        OutProblem = FString::Printf(TEXT("run file '%s' could not be read"), *Out.Path);
        return false;
    }
    const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
    TSharedPtr<FJsonValue> Value;
    if (!FJsonSerializer::Deserialize(Reader, Value) || !Value.IsValid())
    {
        OutProblem = FString::Printf(TEXT("run file '%s' is not JSON: %s"), *Out.Path,
                                     Reader->GetErrorMessage().IsEmpty() ? TEXT("empty") : *Reader->GetErrorMessage());
        return false;
    }
    if (Value->Type != EJson::Object)
    {
        OutProblem = FString::Printf(TEXT("run file '%s' is JSON but not an object: the format is {\"world\": ..., "
                                          "\"volumes\": ...} (RS ADR-0048 decision 2)"), *Out.Path);
        return false;
    }
    Out.Doc = Value->AsObject();
    return true;
}

bool Apply(const FRunFile& File, UThermalWorldSubsystem& Subsys, bool& bOutApplied, FString& OutProblem)
{
    bOutApplied = false;
    // Decision 8: never the editor's world (nor a preview or an inactive one); a game world and PIE only.
    const UWorld* World = Subsys.GetWorld();
    if (!World || (World->WorldType != EWorldType::Game && World->WorldType != EWorldType::PIE)) { return true; }

    // The same two calls as set_environment (Api/Handlers/ThermalHandlers.cpp, MakeSetEnvironment): the
    // whole document is resolved and checked before anything is applied, so a refusal applies nothing.
    // NOTE: over RPC the params also pass the schema check first, which catches a bad world layer
    // before ReadChanges does (reason param_invalid, field 'world'); ReadChanges refuses the same keys
    // and values in every layer itself, so the file, which has no schema check, refuses them too.
    EnvFormat::FChanges Changes;
    EnvFormat::FProblem Problem;
    if (!EnvFormat::ReadChanges(Subsys, File.Doc, Changes, Problem))
    {
        OutProblem = Problem.Message;
        return false;
    }
    EnvFormat::ApplyChanges(Subsys, Changes);   // its decision-4a Warning logs there, and the run goes on
    bOutApplied = true;
    return true;
}

ERefusal RefusalFor(const UWorld& World)
{
    // A PIE world lives in the editor's process, whose unsaved work a forced exit would lose.
    return World.WorldType == EWorldType::PIE ? ERefusal::EndPlaySession : ERefusal::QuitProcess;
}

void ReadCommandLine()
{
    FString Given;
    if (!FindSwitch(FCommandLine::Get(), Given)) { return; }
    FRunFile File;
    FString Problem;
    if (!Read(Given, File, Problem))
    {
        Quit(FString::Printf(TEXT("-RSEnvironment: %s"), *Problem));
        return;
    }
    UE_LOG(LogThermalWorld, Log, TEXT("-RSEnvironment: run file '%s' read; it is applied to each game world at its "
                                      "begin-play (RS ADR-0048 decision 8)"), *File.Path);
    GRunFile = MoveTemp(File);
}

void ApplyAtBeginPlay(UThermalWorldSubsystem& Subsys)
{
    UWorld* World = Subsys.GetWorld();
    if (!GRunFile.IsSet() || !World) { return; }
    const FRunFile& File = GRunFile.GetValue();
    bool bApplied = false;
    FString Problem;
    if (!Apply(File, Subsys, bApplied, Problem))
    {
        const FString Message = FString::Printf(TEXT("-RSEnvironment: run file '%s' refused for world '%s', nothing "
                                                     "applied: %s"), *File.Path, *World->GetName(), *Problem);
        if (RefusalFor(*World) == ERefusal::EndPlaySession) { EndPlaySession(*World, Message); }
        else                                                { Quit(Message); }
        return;
    }
    if (bApplied)
    {
        UE_LOG(LogThermalWorld, Log, TEXT("-RSEnvironment: run file '%s' applied to world '%s'"), *File.Path, *World->GetName());
    }
}
}
