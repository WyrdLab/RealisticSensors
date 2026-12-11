// RsActorNamesCommandlet.cpp — `-run=RsActorNames`: the actor-name rules (RsActorNames.cpp) on a
// level loaded WHOLE from disk. It reads; nothing is changed and nothing is saved. The usage, the
// exit codes and the report's fields are in the header (Utilities/RsActorNamesCommandlet.h).
#include "Utilities/RsActorNamesCommandlet.h"
#include "Core/RsJson.h"   // RS::Json::Serialize — every RS JSON writer goes through it
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/OutputDevice.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"

#if WITH_EDITOR
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectHash.h"
#endif

const TCHAR* const FRsActorNamesTool::Usage =
    TEXT("Usage: -run=RsActorNames -Map=<long package name> -Mode=preview|check "
         "[-Scope=exported|all|class:<ClassName>] [-Restamp] [-AllowStale] [-Report=<file>]. Scope exported (the default): "
         "the actors a writer might write, as rs.ActorNames.Check lists them - a mesh actor with a thermal tag among "
         "them. Exit 0 clean, 1 problems, "
         "2 could not say. A child actor whose only problems are untagged, refused or multi is named in the play world "
         "or not at all; the end of a render judges it: listed, and not a problem here. An actor only a sensor that "
         "exists during play writes: listed, and not a problem here. A name shared with no clash (no two actors under "
         "it written in ONE namespace by writers that clash; a by-name lookup is ambiguous): listed as a Warning, and "
         "not a problem here");

namespace
{
    /** This tool's switches, as written in the usage. */
    const TCHAR* const ToolSwitches[] = { TEXT("Map"), TEXT("Mode"), TEXT("Scope"), TEXT("Report"), TEXT("Restamp"), TEXT("AllowStale") };

    bool ParseToolMode(const FString& Text, ERsActorNamesToolMode& OutMode)
    {
        if (Text.Equals(TEXT("preview"), ESearchCase::IgnoreCase))    { OutMode = ERsActorNamesToolMode::Preview; }
        else if (Text.Equals(TEXT("check"), ESearchCase::IgnoreCase)) { OutMode = ERsActorNamesToolMode::Check; }
        else { return false; }
        return true;
    }

    /** How many single-character edits (insert, delete, replace) turn A into B. */
    int32 EditDistance(const FString& A, const FString& B)
    {
        TArray<int32> Row;
        Row.SetNumUninitialized(B.Len() + 1);
        for (int32 j = 0; j <= B.Len(); ++j) { Row[j] = j; }
        for (int32 i = 1; i <= A.Len(); ++i)
        {
            int32 Diagonal = Row[0];
            Row[0] = i;
            for (int32 j = 1; j <= B.Len(); ++j)
            {
                const int32 Above = Row[j];
                Row[j] = FMath::Min3(Above + 1, Row[j - 1] + 1, Diagonal + (A[i - 1] == B[j - 1] ? 0 : 1));
                Diagonal = Above;
            }
        }
        return Row[B.Len()];
    }

    /** Engine switches that are ONE edit away from one of this tool's and must stay the
     *  engine's: `-Mods=` (one letter from -Mode). Add to it when another is met. */
    const TCHAR* const EngineSwitchesNearOurs[] = { TEXT("Mods") };

    /** The switch of this tool that Key was most likely meant to be, or null. Key is not one of
     *  them. The rule: exactly ONE edit (a letter added, dropped or changed) away from one of the
     *  six, ignoring case — `-Scop`, `-Maps`, `-Restmp`, `-AllowStal`. Nothing wider: the
     *  parameters are the engine's whole command line, and a real engine switch that merely
     *  begins like one of ours (`-ReportExportPath=`) or sits two edits away (`-restart`,
     *  `-export`) must pass. */
    const TCHAR* LooksLikeToolSwitch(const FString& Key)
    {
        for (const TCHAR* EngineSwitch : EngineSwitchesNearOurs)
        {
            if (Key.Equals(EngineSwitch, ESearchCase::IgnoreCase))
            {
                return nullptr;
            }
        }
        const FString Lower = Key.ToLower();
        for (const TCHAR* Switch : ToolSwitches)
        {
            if (EditDistance(Lower, FString(Switch).ToLower()) == 1)
            {
                return Switch;
            }
        }
        return nullptr;
    }

    TArray<TSharedPtr<FJsonValue>> ToolJsonStrings(const TArray<FString>& Strings)
    {
        TArray<TSharedPtr<FJsonValue>> Out;
        Out.Reserve(Strings.Num());
        for (const FString& S : Strings) { Out.Add(MakeShared<FJsonValueString>(S)); }
        return Out;
    }
}

// ============================================================================
// The arguments
// ============================================================================

bool FRsActorNamesTool::ParseParams(const FString& Params, FRsActorNamesToolArgs& Out, FString& OutError)
{
    // Test: RealisticSensors.ActorNames.Tool.ParseParams.
    Out = FRsActorNamesToolArgs();
    OutError.Reset();
    int32 Given[UE_ARRAY_COUNT(ToolSwitches)] = {};
    FString LookAlike, LookAlikeOf;
    const TCHAR* Stream = *Params;
    FString Token;
    while (FParse::Token(Stream, Token, /*bUseEscape*/ false))
    {
        // NOTE: Params is the whole command line after the executable — the project file, -run=
        // and the engine's own switches (-unattended, -nullrhi, -abslog=) are in it. So a switch
        // this tool does not know cannot simply be refused: one that LOOKS like one of this
        // tool's is (below), any other is the engine's and is skipped.
        if (!Token.StartsWith(TEXT("-")))
        {
            continue;
        }
        FString Key, Value;
        const FString Body = Token.RightChop(1);
        if (!Body.Split(TEXT("="), &Key, &Value))
        {
            Key = Body;
        }
        Value = Value.TrimQuotes().TrimStartAndEnd();
        int32 Index = INDEX_NONE;
        for (int32 i = 0; i < UE_ARRAY_COUNT(ToolSwitches); ++i)
        {
            if (Key.Equals(ToolSwitches[i], ESearchCase::IgnoreCase)) { Index = i; break; }
        }
        if (Index == INDEX_NONE)
        {
            if (const TCHAR* Meant = LookAlike.IsEmpty() ? LooksLikeToolSwitch(Key) : nullptr)
            {
                LookAlike = Key;
                LookAlikeOf = Meant;
            }
            continue;
        }
        ++Given[Index];
        switch (Index)
        {
        case 0: Out.Map = Value; break;
        case 1: Out.ModeText = Value; break;
        case 2: Out.Scope = Value; break;
        case 3: Out.ReportFile = Value; break;
        case 4: Out.bRestamp = true; break;
        default: Out.bAllowStale = true; break;
        }
    }

    // A switch that is nearly one of this tool's: refused, not skipped. `-Scop=all` skipped
    // would audit the default scope and answer for the one that was asked.
    if (!LookAlike.IsEmpty())
    {
        OutError = FString::Printf(TEXT("unknown switch -%s: did you mean -%s? %s"), *LookAlike, *LookAlikeOf, Usage);
        return false;
    }
    // Given twice: refused, not "the last one wins" — the engine's own switch parser would keep
    // the FIRST, and a command that names two maps would then audit one of them unseen.
    for (int32 i = 0; i < UE_ARRAY_COUNT(ToolSwitches); ++i)
    {
        if (Given[i] > 1)
        {
            OutError = FString::Printf(TEXT("-%s is given more than once: give it once. %s"), ToolSwitches[i], Usage);
            return false;
        }
    }
    if (Out.Map.IsEmpty())
    {
        OutError = FString::Printf(TEXT("no -Map=<long package name>. %s"), Usage);
        return false;
    }
    if (Out.ModeText.IsEmpty())
    {
        OutError = FString::Printf(TEXT("no -Mode=. %s"), Usage);
        return false;
    }
    // Refused, never guessed: an unknown mode that fell back to `check` would report on a level
    // as if that had been asked.
    if (!ParseToolMode(Out.ModeText, Out.Mode))
    {
        OutError = FString::Printf(
            TEXT("unknown mode '%s': a mode is preview | check. This tool reads; a level is tagged in an editor "
                 "process (the plugin's Content/Python/tag_actor_names.py). %s"), *Out.ModeText, Usage);
        return false;
    }
    if (Given[2] > 0)
    {
        FRsActorNameScope Scope;
        if (!FRsActorNameScope::Parse(Out.Scope, Scope))
        {
            OutError = FString::Printf(TEXT("unknown scope '%s': a scope is exported | all | class:<ClassName>. %s"), *Out.Scope, Usage);
            return false;
        }
        if (Scope.Kind == ERsActorNameScopeKind::Selection)
        {
            OutError = TEXT("scope 'selection' is the editor's: nothing is selected on a command line. Use exported, "
                            "all or class:<ClassName>");
            return false;
        }
    }
    // A switch that would change nothing in the mode asked for is a misunderstanding, said here
    // rather than ignored: `-Mode=check -Restamp` reads as "check and fix".
    if (Out.bRestamp && Out.Mode != ERsActorNamesToolMode::Preview)
    {
        OutError = FString::Printf(TEXT("-Restamp goes with -Mode=preview: mode '%s' plans nothing"), *Out.ModeText);
        return false;
    }
    if (Out.bAllowStale && Out.Mode != ERsActorNamesToolMode::Check)
    {
        OutError = FString::Printf(TEXT("-AllowStale goes with -Mode=check: mode '%s' judges a stale name as it is"), *Out.ModeText);
        return false;
    }
    return true;
}

// ============================================================================
// The result
// ============================================================================

int32 FRsActorNamesToolRun::GetExitCode() const
{
    // Test: RealisticSensors.ActorNames.Tool.ExitCode.
    if (!Error.IsEmpty() || !bHasAudit || !Audit.Error.IsEmpty())
    {
        return 2;
    }
    // Anything that is not clean is 1: "problems", and "incomplete" too (this tool's own audit
    // never is — it loads everything — but 0 must never mean anything but clean). A row named in
    // the play world or not at all is not a problem (FRsActorNameRow::IsPlayWorldOnly), nor one only
    // a play-time sensor writes (FRsActorNameRow::bPlayTimeOnlyRoute), nor a name shared only with
    // actors nothing writes beside it (FRsActorNameRow::bSharedWithUnexported): a level whose only
    // rows are such exits 0, as render_api renders it (owner's decisions 2026-10-14, 2026-10-19).
    return Audit.IsClean() ? 0 : 1;
}

const TCHAR* FRsActorNamesToolRun::GetVerdict() const
{
    return (!Error.IsEmpty() || !bHasAudit) ? TEXT("refused") : Audit.GetVerdict();
}

FString FRsActorNamesToolRun::ToJson() const
{
    // The field list is the header's: change the two together.
    // Test: RealisticSensors.ActorNames.Tool.ReportJson.
    const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
    Root->SetStringField(TEXT("map"), Map);
    Root->SetStringField(TEXT("mode"), Mode);
    Root->SetNumberField(TEXT("exit_code"), GetExitCode());
    // A refused audit is why the exit code is 2 as much as a failed load is: one field says it.
    Root->SetStringField(TEXT("error"), !Error.IsEmpty() ? Error : (bHasAudit ? Audit.Error : FString()));

    TArray<TSharedPtr<FJsonValue>> LevelValues;
    for (const FRsActorNamesToolLevel& Level : Levels)
    {
        const TSharedRef<FJsonObject> L = MakeShared<FJsonObject>();
        L->SetStringField(TEXT("package"), Level.Package);
        L->SetBoolField(TEXT("partitioned"), Level.bPartitioned);
        L->SetBoolField(TEXT("external_actors"), Level.bExternalActors);
        L->SetNumberField(TEXT("actor_packages_loaded"), Level.ActorPackagesLoaded);
        L->SetNumberField(TEXT("actors"), Level.Actors);
        LevelValues.Add(MakeShared<FJsonValueObject>(L));
    }
    Root->SetArrayField(TEXT("levels"), LevelValues);
    if (bHasAudit)
    {
        Root->SetObjectField(TEXT("audit"), Audit.ToJsonObject());
    }

    return RS::Json::Serialize(Root, RS::Json::EStyle::Pretty);
}

// ============================================================================
// The run
// ============================================================================

#if WITH_EDITOR
namespace
{
    /** A level loaded whole. The objects are held: nothing else references an actor that was
     *  loaded from its own file into a level that never listed it (a partitioned level), and a
     *  garbage collection during a long load would take it. */
    struct FLoadedLevel
    {
        TArray<UWorld*> Worlds;
        TArray<TStrongObjectPtr<UObject>> Held;
    };

    /** Every actor that belongs to Level, in or out of its Actors list.
     *  NOTE: by OUTER, not by ULevel::Actors. The actors of a partitioned level are loaded here
     *  one file at a time, and an actor loaded that way is outered to its level without being
     *  added to the list (World Partition adds it when IT loads the actor; nothing has here). */
    void CollectLevelActors(const ULevel* Level, TArray<AActor*>& OutActors)
    {
        ForEachObjectWithOuter(Level, [&OutActors](UObject* Object)
        {
            AActor* Actor = Cast<AActor>(Object);
            if (IsValid(Actor) && !Actor->IsTemplate())
            {
                OutActors.Add(Actor);
            }
        }, EGetObjectsFlags::None);
    }

    /** Does the actor file hold an actor of Level? A file can load as a package and hold none:
     *  its actor's class is missing (the actor is not created), or the file is an orphan whose
     *  actor belongs to another level. */
    bool HoldsAnActorOf(const UPackage* ActorPackage, const ULevel* Level)
    {
        bool bFound = false;
        ForEachObjectWithPackage(ActorPackage, [&bFound, Level](UObject* Object)
        {
            const AActor* Actor = Cast<AActor>(Object);
            bFound = IsValid(Actor) && !Actor->IsTemplate() && Actor->GetOuter() == Level;
            return !bFound;
        }, EGetObjectsFlags::None);
        return bFound;
    }

    void LoadMapRecursive(const FString& MapPackageName, TSet<FString>& Visited, FLoadedLevel& Loaded,
                          TArray<FRsActorNamesToolLevel>& OutLevels, TArray<FString>& OutErrors)
    {
        if (Visited.Contains(MapPackageName))
        {
            return;
        }
        Visited.Add(MapPackageName);

        // Asked first: LoadPackage on a name with no file logs its own errors and can leave an
        // empty package behind.
        if (!FPackageName::IsValidLongPackageName(MapPackageName) || !FPackageName::DoesPackageExist(MapPackageName))
        {
            OutErrors.Add(FString::Printf(
                TEXT("%s: no such map on disk (a long package name, as /Game/Maps/MyMap — not a file path)"), *MapPackageName));
            return;
        }
        UPackage* Package = LoadPackage(nullptr, *MapPackageName, LOAD_None);
        UWorld* World = Package ? UWorld::FindWorldInPackage(Package) : nullptr;
        if (Package && !World)
        {
            // A map that was renamed leaves a redirector under its old name, and a level that
            // still lists the old name loads the new map through it — as the engine's own
            // streaming does. Followed, and the map is then known by its real package.
            // Ref: ULevelStreaming::RequestLevel (Engine, LevelStreaming.cpp:1647-1654).
            // DEBT: no automation test — a redirector is a saved asset. The proper version is a
            // test over a saved map whose sublevel was renamed and whose reference was not fixed.
            World = UWorld::FollowWorldRedirectorInPackage(Package);
            Package = World ? World->GetOutermost() : Package;
            if (World && Visited.Contains(Package->GetName()))
            {
                return;   // reached before, under its own name
            }
            if (World)
            {
                Visited.Add(Package->GetName());
            }
        }
        if (!World || !World->PersistentLevel)
        {
            OutErrors.Add(FString::Printf(TEXT("%s: did not load as a map"), *MapPackageName));
            return;
        }
        ULevel* Level = World->PersistentLevel;
        Loaded.Worlds.Add(World);
        Loaded.Held.Emplace(World);

        FRsActorNamesToolLevel Info;
        Info.Package = Package->GetName();
        Info.bPartitioned = Level->bIsPartitioned;
        Info.bExternalActors = Level->IsUsingExternalActors();
        if (Info.bExternalActors)
        {
            // One file per actor. A level that is NOT partitioned loads those files itself as it
            // loads; a PARTITIONED one loads none of them (World Partition streams them), so a
            // walk of the bare level would see almost no actor. Either way every file is asked
            // for here: an already loaded package comes straight back, and a file that does not
            // load — or loads and holds no actor of this level — is an ERROR; the level's own
            // load only logs it.
            // Ref: ULevel::PostLoad (Engine, Level.cpp:1404-1458).
            for (const FString& ActorPackageName : Level->GetOnDiskExternalActorPackages())
            {
                UPackage* ActorPackage = LoadPackage(nullptr, *ActorPackageName, LOAD_None);
                if (!ActorPackage)
                {
                    OutErrors.Add(FString::Printf(TEXT("%s: actor file %s did not load"), *MapPackageName, *ActorPackageName));
                }
                else if (!HoldsAnActorOf(ActorPackage, Level))
                {
                    OutErrors.Add(FString::Printf(
                        TEXT("%s: actor file %s holds no actor of this level (its actor's class is missing, or the file "
                             "belongs to another level)"), *MapPackageName, *ActorPackageName));
                }
                else
                {
                    ++Info.ActorPackagesLoaded;
                    Loaded.Held.Emplace(ActorPackage);
                }
            }
        }
        TArray<AActor*> Actors;
        CollectLevelActors(Level, Actors);
        Info.Actors = Actors.Num();
        for (AActor* Actor : Actors)
        {
            Loaded.Held.Emplace(Actor);
        }
        OutLevels.Add(MoveTemp(Info));

        // A sublevel the map lists whose file is not on disk: the engine has already taken it out
        // of the list below, with one Display line. An audit of the rest would be an audit of a
        // level with a hole in it, called complete.
        TArray<FString> Dropped;
        FRsActorNames::FindDroppedSublevels(World, Dropped);
        for (const FString& Missing : Dropped)
        {
            OutErrors.Add(FString::Printf(
                TEXT("%s: it lists the streaming sublevel %s, whose map file is not on disk (restore the file, or "
                     "remove the sublevel from the level in the editor and save)"), *MapPackageName, *Missing));
        }

        // Each sublevel as its OWN world: nothing is streamed in, so the rows' paths carry the
        // sublevel's own package and two sublevels' actors of one internal name stay apart.
        for (const ULevelStreaming* Streaming : World->GetStreamingLevels())
        {
            if (!Streaming)
            {
                continue;
            }
            const FString Sub = Streaming->GetWorldAssetPackageName();
            if (!Sub.IsEmpty())
            {
                LoadMapRecursive(Sub, Visited, Loaded, OutLevels, OutErrors);
            }
        }
    }
}
#endif // WITH_EDITOR

FRsActorNamesToolRun FRsActorNamesTool::Run(const FRsActorNamesToolArgs& Args)
{
    FRsActorNamesToolRun Run;
    Run.Map = Args.Map;
    Run.Mode = Args.ModeText;
#if WITH_EDITOR
    FLoadedLevel Loaded;
    TSet<FString> Visited;
    TArray<FString> LoadErrors;
    LoadMapRecursive(Args.Map, Visited, Loaded, Run.Levels, LoadErrors);
    // ANY part that did not load: nothing is audited. An audit of the rest would compare names
    // across a level with a hole in it.
    if (LoadErrors.Num() > 0)
    {
        Run.Error = FString::Join(LoadErrors, TEXT("; "));
        return Run;
    }

    // The actors of every loaded world, in a stable order (object iteration is not one).
    TArray<AActor*> Actors;
    for (const UWorld* World : Loaded.Worlds)
    {
        CollectLevelActors(World->PersistentLevel, Actors);
    }
    Actors.Sort([](const AActor& A, const AActor& B) { return A.GetPathName() < B.GetPathName(); });

    const bool bPreview = Args.Mode == ERsActorNamesToolMode::Preview;
    Run.Audit = FRsActorNames::AuditActors(Loaded.Worlds[0], Actors, Args.Scope,
        /*bRestamp*/ bPreview && Args.bRestamp, /*bAllowStale*/ !bPreview && Args.bAllowStale);
    Run.bHasAudit = true;
#else
    Run.Error = TEXT("this is not an editor build: a level is audited from the command line with the editor's "
                     "executable (UnrealEditor-Cmd.exe)");
#endif
    return Run;
}

int32 FRsActorNamesTool::Finish(const FRsActorNamesToolRun& Result, const FString& ReportFile, FOutputDevice& Ar)
{
    if (Result.bHasAudit)
    {
        FRsActorNames::PrintAudit(Result.Audit, Ar);
    }
    if (!Result.Error.IsEmpty())
    {
        Ar.Logf(ELogVerbosity::Error, TEXT("[ActorNames] %s"), *Result.Error);
    }

    int32 ExitCode = Result.GetExitCode();
    // Test: RealisticSensors.ActorNames.Tool.ReportIsWrittenOrTheRunIsRefused.
    if (!ReportFile.IsEmpty()
        && !FFileHelper::SaveStringToFile(Result.ToJson(), *ReportFile, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
    {
        Ar.Logf(ELogVerbosity::Error, TEXT("[ActorNames] could not write the report to '%s'"), *ReportFile);
        ExitCode = 2;
    }
    Ar.Logf(ExitCode == 0 ? ELogVerbosity::Display : ExitCode == 1 ? ELogVerbosity::Warning : ELogVerbosity::Error,
        TEXT("[ActorNames] %s: %s (exit %d)"), *Result.Map, ExitCode == 2 ? TEXT("refused") : Result.GetVerdict(), ExitCode);
    return ExitCode;
}

int32 FRsActorNamesTool::Main(const FString& Params, FOutputDevice& Ar)
{
    FRsActorNamesToolArgs Args;
    FString ParseError;
    const bool bParsed = ParseParams(Params, Args, ParseError);

    // A report left by an earlier run goes FIRST: if this process dies before it writes its own,
    // whatever waits for the file must not find the old exit code in it.
    // Test: RealisticSensors.ActorNames.Tool.ReportIsWrittenOrTheRunIsRefused.
    FRsActorNamesToolRun Result;
    if (!Args.ReportFile.IsEmpty() && IFileManager::Get().FileExists(*Args.ReportFile))
    {
        // ...but never by force. A read-only file at the report's path was made so by someone:
        // it is left as it is, the run is refused, and nothing is audited.
        if (IFileManager::Get().IsReadOnly(*Args.ReportFile))
        {
            Result.Map = Args.Map;
            Result.Mode = Args.ModeText;
            Result.Error = FString::Printf(
                TEXT("the report file '%s' exists and is read-only: it is not replaced, and nothing was audited. "
                     "Make it writable, remove it, or name another file"), *Args.ReportFile);
            return Finish(Result, FString(), Ar);
        }
        IFileManager::Get().Delete(*Args.ReportFile, /*RequireExists*/ false, /*EvenReadOnly*/ false, /*Quiet*/ true);
    }

    if (bParsed)
    {
        Result = Run(Args);
    }
    else
    {
        Result.Map = Args.Map;
        Result.Mode = Args.ModeText;
        Result.Error = ParseError;
    }
    return Finish(Result, Args.ReportFile, Ar);
}

URsActorNamesCommandlet::URsActorNamesCommandlet()
{
    IsClient = false;
    IsEditor = true;
    IsServer = false;
    LogToConsole = true;
    // NOTE: without this the engine turns an exit code 0 into 1 whenever ANY error was logged
    // during the run — a missing texture in the map would make a clean level exit 1, "it has
    // problems". The exit code here is this tool's verdict and nothing else.
    // Ref: FEngineLoop::PreInitPostStartupScreen (Launch, LaunchEngineLoop.cpp:4217-4224).
    UseCommandletResultAsExitCode = true;
}

int32 URsActorNamesCommandlet::Main(const FString& Params)
{
    return FRsActorNamesTool::Main(Params, *GLog);
}
