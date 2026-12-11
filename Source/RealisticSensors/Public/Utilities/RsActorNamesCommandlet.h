// RsActorNamesCommandlet.h — the command line for actor names (RS ADR-0024): the audit of
// Utilities/RsActorNames.h, run on a level AS IT IS ON DISK, with no editor window. It READS:
// it changes nothing and saves nothing.
//
//   UnrealEditor-Cmd.exe <Project.uproject> -run=RsActorNames -Map=<long package name>
//       -Mode=preview|check [-Scope=exported|all|class:<ClassName>] [-Restamp] [-AllowStale]
//       [-Report=<file>] [-unattended -nullrhi]
//
// It is the COMPLETE check. The console commands (rs.ActorNames.*) see what an editor session has
// loaded; this loads the whole level: the map, every one-file-per-actor package of a level that
// stores its actors that way (partitioned or not), and every streaming sublevel, recursively —
// each sublevel as its own world, and a sublevel listed under the old name of a renamed map is
// reached through its redirector. Names are compared across the union. The level's mark is read
// from the TOP map's WorldSettings only.
// NOT loaded: the levels a level-instance actor refers to (their actors are named in the
// instance's own level: run the tool on that map; the level-instance actor itself is a row here),
// and the tile levels of a World Composition world (they are not streaming sublevels of the map).
//
// TAGGING is not here. A tag has to be saved, and a map is saved correctly by an editor whose
// world is initialized: Content/Python/tag_actor_names.py runs the tag in a headless editor
// process and saves through the editor's own save. This tool then says what is on disk.
//
// MODES
//   preview  the audit with its plan (what a tag would stamp or block).
//            `-Restamp` plans a rewrite of stale, refused and multi-tagged names too.
//   check    the audit. `-AllowStale`: a name that differs from the label is not a problem.
// `-Scope` as the console commands take it, but for `selection`, which is refused: there is none
// on a command line. None given: the top map's mark, else exported. `exported` is the actors a
// writer might write (ERsActorNameScopeKind::Exported): a sensor host, an RS_Track actor, a
// property tracker, an actor a segmentation sensor labels (a tag of the world's label prefix, RS_Seg= by
// default), and an actor with a mesh that carries a thermal tag (RS_Thermal=
// whatever the level holds, or the ThermalTagPrefix of a Stencil-mode thermal sensor of the level).
//
// EXIT CODE
//   0  the level as it is on disk is clean. A CHILD actor whose only problems are untagged,
//      refused or multi (FRsActorNameRow::IsPlayWorldOnly: a child of a placed parent named by Set
//      RS Name from the parent's BeginPlay), is listed as its own kind, "named in the play world or
//      not at all; a recording judges them", and does NOT make the exit code 1: the play world is
//      where it is named, and the end of the render judges every output (owner's decisions
//      2026-10-14, 2026-10-15 (b)). Any other unnameable actor — a level instance's, a transient one
//      — stays a problem.
//      Nor does a row only a play-time sensor writes (FRsActorNameRow::bPlayTimeOnlyRoute: a writer
//      might write it, none of the level will — the RS_Seg default with no segmentation sensor of
//      the level that labels it and writes instance maps, the default thermal tag on a mesh with no
//      Stencil sensor of the level that allocates for it and writes its config): listed, stamped by
//      a tag, exit 0 (owner's decision 2026-10-19, Q-B).
//      Nor does a name an actor shares only with actors no writer of the level writes beside it in
//      one namespace (FRsActorNameRow::bSharedWithUnexported): the data is correct, and a by-name
//      lookup is ambiguous — listed with a Warning line, exit 0 (owner's decision 2026-10-14)
//   1  it has problems — a nameable untagged actor a writer of the level will write, a name two
//      or more actors are written under in one namespace (unnameable or not), stale on a marked
//      level, ...
//   2  the command could not say: bad arguments, a map that did not load, an actor file that did
//      not load or holds no actor of its level, a streaming sublevel whose map file is not on
//      disk, a refused audit (an unknown level mark, a class no actor has), a report that could
//      not be written
//
// THE REPORT (`-Report=<file>`, an absolute path). A file of that name left by an earlier run is
// deleted first — unless it is read-only: that one is left as it is and the run is refused (exit
// 2, nothing audited). The report is then written for EVERY outcome, exit 2 included:
//   {
//     "map":       the -Map argument
//     "mode":      the -Mode argument, as given
//     "exit_code": 0 | 1 | 2
//     "error":     why the exit code is 2; "" otherwise
//     "levels":    [ { "package", "partitioned": bool, "external_actors": bool,
//                      "actor_packages_loaded": one-file-per-actor packages loaded for it,
//                      "actors": actors it holds } ]  — the top map first
//     "audit":     the audit (the JSON of Utilities/RsActorNames.h); absent when the run stopped
//                  before one
//   }
// The log carries the audit as FRsActorNames::PrintAudit prints it and ends with one line:
// `[ActorNames] <map>: <verdict> (exit N)`.
//
// Editor builds only: the game build compiles the class but its run refuses (exit 2).
#pragma once

#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "Utilities/RsActorNames.h"
#include "RsActorNamesCommandlet.generated.h"

class FOutputDevice;

enum class ERsActorNamesToolMode : uint8
{
    Preview,
    Check,
};

/** The command line, parsed. */
struct REALISTICSENSORS_API FRsActorNamesToolArgs
{
    /** -Map: the top map's long package name. */
    FString Map;
    ERsActorNamesToolMode Mode = ERsActorNamesToolMode::Check;
    /** -Mode as it was given (kept for the report of a run whose mode did not parse). */
    FString ModeText;
    /** -Scope as given; empty when none was. */
    FString Scope;
    bool bRestamp = false;
    bool bAllowStale = false;
    /** -Report; empty when none was asked for. */
    FString ReportFile;
};

/** One map the run loaded. */
struct REALISTICSENSORS_API FRsActorNamesToolLevel
{
    FString Package;
    bool bPartitioned = false;
    bool bExternalActors = false;
    int32 ActorPackagesLoaded = 0;
    int32 Actors = 0;
};

/** What one run found: everything the report says. */
struct REALISTICSENSORS_API FRsActorNamesToolRun
{
    FString Map;
    FString Mode;

    /** Why the run could not say what the level's state is: exit 2. */
    FString Error;

    TArray<FRsActorNamesToolLevel> Levels;

    bool bHasAudit = false;
    FRsActorNameAudit Audit;

    /** 2 with an Error, without an audit, or with a refused one; else 0 for a clean audit, 1 for
     *  any other verdict.
     *  @return 2, 0 or 1 as above. */
    int32 GetExitCode() const;

    /** "refused" with an Error or without an audit; else the audit's verdict.
     *  @return "refused", or FRsActorNameAudit::GetVerdict (itself "refused" for a refused
     *          audit). */
    const TCHAR* GetVerdict() const;

    /** The report; the field list is at the top of this file.
     *  @return The report as pretty-printed JSON. `error` is Error, else the audit's Error;
     *          `audit` is present only with bHasAudit. */
    FString ToJson() const;
};

/**
 * FRsActorNamesTool
 *
 * The command line's parts, apart from the UCommandlet so that tests can call them.
 */
class REALISTICSENSORS_API FRsActorNamesTool
{
public:
    static const TCHAR* const Usage;

    /**
     * The commandlet's parameters -> arguments. False with the reason for: no -Map or no -Mode;
     * ANY of this tool's switches given twice; an unknown mode; an unknown scope; scope
     * `selection`; -Restamp with mode check; -AllowStale with mode preview; and a switch that is
     * none of this tool's but is ONE edit away from one (`-Scop=all`, `-Maps=`, `-Restmp`): a
     * typo that was skipped would run the audit with the default instead. Out is filled as far
     * as it parsed either way (the report of a refused run needs -Report).
     *
     * "One edit": a letter added, dropped or changed, ignoring case, against Map, Mode, Scope,
     * Report, Restamp, AllowStale — and not an engine switch known to sit that close (`-Mods=`).
     * Any other switch is the engine's (-unattended, -nullrhi, -abslog=, -ReportExportPath=,
     * -restart) and is skipped: the parameters are the whole command line.
     *
     * @param Params    The commandlet's parameters. Switch names are matched without case; a
     *                  value is trimmed of quotes and whitespace; a token not starting with `-` is
     *                  skipped.
     * @param Out       Reset, then filled.
     * @param OutError  Reset; on false, the reason (with the usage text for most).
     * @return true when the arguments are complete and consistent; false for any case above.
     */
    static bool ParseParams(const FString& Params, FRsActorNamesToolArgs& Out, FString& OutError);

    /** Load the level whole and audit it. Editor builds; refused (Error) otherwise.
     *  @param Args  The parsed arguments.
     *  @return The run: Map, Mode (the mode text) and Levels; Error (the load errors joined with
     *          "; ") and no audit when anything did not load; else the audit (AuditActors over
     *          the loaded actors, sorted by path), with -Restamp read only in preview and
     *          -AllowStale only in check. */
    static FRsActorNamesToolRun Run(const FRsActorNamesToolArgs& Args);

    /** Log a run (the audit, the error, then the one verdict line) and write its report when
     *  ReportFile is not empty. Returns the exit code: the run's, or 2 when the report could not
     *  be written — a report that was asked for and is not there reads as a run that never
     *  happened.
     *  @param Result      The run.
     *  @param ReportFile  Where the report is written (UTF-8, no BOM); empty for none.
     *  @param Ar          Where the log lines go.
     *  @return 0, 1 or 2: Result.GetExitCode(), or 2 when the report could not be written. */
    static int32 Finish(const FRsActorNamesToolRun& Result, const FString& ReportFile, FOutputDevice& Ar);

    /** Parse, delete a report left by an earlier run (a read-only one is not deleted: the run is
     *  refused), run, Finish. Returns the exit code.
     *  @param Params  The commandlet's parameters.
     *  @param Ar      Where the log lines go.
     *  @return 0, 1 or 2 (Finish's); 2 for arguments that do not parse (the report, when
     *          -Report parsed, is still written) and for a read-only report file (which is left
     *          as it is, and no report is written). */
    static int32 Main(const FString& Params, FOutputDevice& Ar);
};

/** The `-run=RsActorNames` commandlet: audits a level's actor names as they are saved on disk, in
 *  preview or check mode, and changes nothing in the level (it deletes and writes only its -Report file).
 *  Its switches and exit codes are in this file's header. */
UCLASS()
class URsActorNamesCommandlet : public UCommandlet
{
    GENERATED_BODY()

public:
    URsActorNamesCommandlet();
    virtual int32 Main(const FString& Params) override;
};
