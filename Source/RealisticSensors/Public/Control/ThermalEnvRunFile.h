// ThermalEnvRunFile.h
//
// The run file (RS ADR-0048 decision 8): `-RSEnvironment=<path>` on the command line names a JSON file
// in the environment format (Control/ThermalEnvFormat.h), read once per process and applied to each
// game world before its first frame, through the same ReadChanges and ApplyChanges as set_environment,
// so a file and a call cannot read one document two ways. Never applied to an editor world. A missing
// file or bad JSON logs one Error naming the file and the problem, and the engine quits with a failure
// code. A document ReadChanges refuses (an unknown volume name, among the rest) does the same in a game
// process; in a PIE world it ends that PIE session instead, and the editor stays up (decision 8's
// amendment). There is no ini route.
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

class UThermalWorldSubsystem;
class UWorld;

namespace RS::Thermal::EnvRunFile
{
    /** A run file, read and parsed; nothing in it resolved or checked against a world yet. */
    struct FRunFile
    {
        /** The full path that was read (ResolvePath of the path given). */
        FString Path;
        /** The document: a JSON object. */
        TSharedPtr<FJsonObject> Doc;
    };

    /** What a refused document does to the process (decision 8 and its amendment). */
    enum class ERefusal : uint8
    {
        /** One Error, then the process quits with exit code 1: a game process. */
        QuitProcess,
        /** One Error, then the PIE session ends; the editor stays up. */
        EndPlaySession,
    };

    /** The switch's value on a command line: `-RSEnvironment=<path>` (or `/RSEnvironment=`), the key at
     *  the start of a token (the line's start or after whitespace, the whole token possibly in quotes),
     *  matched ignoring case; the value up to the next whitespace, or the closing quote of a quoted value
     *  or token. The first such token wins. An empty value is found, and empty (Read refuses it); a key
     *  inside a longer token (`-XRSEnvironment=`) is not the switch.
     *  @param CommandLine  The command line.
     *  @param OutGiven     The value, when the switch is there (possibly empty).
     *  @return True when the command line holds the switch. */
    REALISTICSENSORS_API bool FindSwitch(const TCHAR* CommandLine, FString& OutGiven);

    /** The file a run-file path names: an absolute path as given, a relative one against the project
     *  directory (FPaths::ProjectDir()), never the process's working directory, which a launcher sets.
     *  @param Given  The path, as on the command line.
     *  @return The full path. */
    REALISTICSENSORS_API FString ResolvePath(const FString& Given);

    /** Read and parse a run file. Never logs.
     *  @param Given       The path, as on the command line (ResolvePath resolves it).
     *  @param Out         The file, when it was read.
     *  @param OutProblem  What is wrong, naming the full path, when it was not: no path, missing,
     *                     unreadable, not JSON, or JSON that is not an object.
     *  @return False, with OutProblem set, when the file is missing or is not a JSON object. */
    REALISTICSENSORS_API bool Read(const FString& Given, FRunFile& Out, FString& OutProblem);

    /** Apply a run file to a subsystem's world, as set_environment does: ReadChanges resolves and checks
     *  the whole document against the world's registered volumes, then ApplyChanges lays it on (its
     *  decision-4a Warning, if any, logs as it does for the RPC). A world that is neither a game world
     *  nor a PIE world (the editor's, a preview) is left untouched. Never logs an Error.
     *  @param File        The file, from Read.
     *  @param Subsys      The world's thermal subsystem.
     *  @param bOutApplied True when the document was applied; false when the world is not a game or PIE
     *                     world, or the document was refused.
     *  @param OutProblem  Why the document was refused, naming its path in the document, when it was.
     *  @return False, with OutProblem set, when ReadChanges refused the document (nothing applied). */
    REALISTICSENSORS_API bool Apply(const FRunFile& File, UThermalWorldSubsystem& Subsys, bool& bOutApplied,
                                    FString& OutProblem);

    /** What a refused document does in a world: a PIE world ends its session, any other the process.
     *  @param World  The world the document was refused for.
     *  @return The action. */
    REALISTICSENSORS_API ERefusal RefusalFor(const UWorld& World);

    /** At module startup: read the file `-RSEnvironment=` names, once per process. A missing file or bad
     *  JSON is then known before any world exists: one Error naming the path and the problem, and the
     *  engine quits with a failure code, editor included (nothing is open yet). No switch: nothing. */
    void ReadCommandLine();

    /** At a world's begin-play (after every actor's BeginPlay, before its first tick): apply the
     *  process's run file to it, when there is one and the world is a game or PIE world. A refused
     *  document: one Error naming the file and the problem, then RefusalFor's action.
     *  @param Subsys  The world's thermal subsystem. */
    void ApplyAtBeginPlay(UThermalWorldSubsystem& Subsys);
}
