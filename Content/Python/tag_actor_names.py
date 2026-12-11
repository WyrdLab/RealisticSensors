"""tag_actor_names.py — tag a level's actor names (RS ADR-0024) WITHOUT the editor window.

Stamps `RS_Name:<label, path-sanitized>` on the actors of the level the editor has open, marks
the level, SAVES what that changed through the editor's own save, and writes a report. The
rules — which actors, which value, what is blocked — are the plugin's C++
(`unreal.RsActorNameLibrary`: the console command `rs.ActorNames.Tag` runs the same code). This
script only loads the level whole, calls the library, saves exactly the packages it names, and
checks what the save did.

Why an editor process and not a commandlet: a map is saved correctly by an editor whose world is
initialized and stays so. The read-only half IS a commandlet (`-run=RsActorNames
-Mode=preview|check`, `Public/Utilities/RsActorNamesCommandlet.h`), and it is the judge of what is
on disk: run it, in a new process, after this.

Headless — the map is the one on the command line:

    UnrealEditor-Cmd.exe <Project.uproject> <map package> -unattended -nullrhi
        -ExecutePythonScript="<plugin>/Content/Python/tag_actor_names.py --scope exported
                              [--restamp] --report D:/out/tag.json"

    ... tag_actor_names.py --unmark --report D:/out/unmark.json      # remove the level's mark

  Write the script's path with FORWARD slashes: once arguments follow it, the engine reads the
  quoted value as a command string and a backslash as an escape (`C:\\temp` arrives as `C:<tab>emp`).

In an open editor (Output Log, Python):

    import tag_actor_names
    tag_actor_names.run(scope="exported", restamp=False, report="D:/out/tag.json")

THE REPORT IS THE INTERFACE, and `--report` is required. The editor's exit status says nothing
about the script's result: a headless editor exited 0 whether the script finished, raised or
called `sys.exit(3)`, and exited 5 after runs that had finished with `ok: true` (measured on UE
5.8.3), so a caller that tests `$?` learns nothing. The report's path is proven BEFORE
anything is changed: a placeholder (`"ok": false, "error": "run did not finish"`) is written
there first, over a report left by an earlier run, and a run that cannot write it changes
nothing. A READ-ONLY file at that path is never replaced: the run is refused — and then the old
file is still there, saying whatever an earlier run said, and nothing tells the caller that this
run was refused. The script cannot fix that from inside: USE A FRESH REPORT PATH PER RUN, or
delete the old report first. The real report is written for every outcome after the
placeholder; a placeholder still there means the run died. Read `ok`:

    {
      "report_version":  2
      "ok":              bool: nothing refused, no error, and the save verified
      "map":             the level's package name
      "action":          "tag" | "unmark"
      "scope", "restamp": as asked ("" scope: the level's mark, else exported)
      "refused":         why NOTHING was changed or saved; "" otherwise
      "error":           a failure of the script itself (a traceback); "" otherwise
      "levels":          [ { "package", "file" } ]: the maps the level is made of (the persistent
                         level and its loaded streaming sublevels, hidden ones included; not the
                         levels of level instances), as the plugin's audit lists them
      "loaded":          { "partitioned": bool, "actor_descs": descriptors of a partitioned level,
                           "not_loaded_before", "not_loaded_after": the audit's count before and
                           after the script asked the editor to load every actor }
      "packages_dirty_before": every package the editor called dirty before the tag. One that
                         belongs to the level REFUSES the run (below); the others are not saved
                         here and are listed
      "before":          the audit whose plan was applied (unmark: the audit before it); the JSON
                         of Public/Utilities/RsActorNames.h
      "tagged":          actors whose tags were rewritten
      "mark_written", "mark_removed": bool
      "packages_touched": what the library said to save
      "save_call_ok":    what the editor's save returned
      "packages_saved":  [ { "package", "file", "mtime_moved": bool, "still_dirty": bool,
                             "size_before", "size_after": bytes (a stamp changes a file by tens
                             of bytes: a large change is something to look at),
                             "saved": mtime_moved and not still_dirty } ] — one per touched package
      "also_saved_with_map": [ { "map", "package", "file", "mtime_moved", "size_before",
                             "size_after" } ]: the separate built-data package of a touched map.
                         The editor's map save writes it with the map whether it changed or not;
                         it is expected, and is not a failure
      "other_packages_dirty": packages dirty after the save that are not in packages_touched
      "other_files_changed":  files of the level that changed, appeared or went and are neither
                         a touched package nor its map's built data
      "save_verified":   every touched package saved, no other file of the level changed, and no
                         package dirty that was not already
      "after":           the audit AFTER the save, of the live editor world
      "on_disk":         one line: the verdict on what is on disk is the commandlet's
    }

REFUSED, nothing changed and nothing saved:
  - the level, one of its sublevels or one of its actor files is ALREADY DIRTY (unsaved work, or
    a package the load itself dirtied): the editor's map save writes every dirty actor file of
    the map with it, so this run would save changes that are not its own — and a level left dirty
    by a failed earlier run would otherwise be reported clean while the disk is not. Save or
    discard your changes first;
  - the level lists a streaming sublevel whose map file was missing when it was opened: the
    editor dropped the sublevel, and a save would write the level without it;
  - part of the level is still not loaded after the editor was asked to load every actor. On a
    partitioned level that is what a DATA LAYER that is not loaded in the editor does: the
    editor's loader honours its data-layer filters, so such a level is refused until the layer is
    loaded in the editor (and that setting saved) or the audit is run per layer by hand;
  - the editor did not return the level's actor descriptors;
  - whatever the library refuses (an unknown scope, an unknown level mark, a game world).

LIMITS. The level must not be open in another editor: that editor still holds the old tags and
writes them back at its next save. Actor files a level keeps under ANOTHER mount point than its
map (external data layers, content bundles) are not seen by the dirty refusal or by the watch of
changed files: a level that uses them is tagged, but those two checks do not cover such files. The files must be writable (a level under source control:
check it out first, or enable the provider in the editor so its save does). The content of a
LEVEL INSTANCE is not named from the level that places it: its actors are `unnameable` here, are
never stamped, and nothing of the instanced level is saved (name it in the instance's own level;
two placements of one level share those names). In an OPEN editor (`run(...)`) the script does
not quit, and it leaves every actor of a partitioned level loaded.

The pure parts (arguments, paths, the before/after comparison, the report's shape) import without
`unreal` and are unit-tested: `ExternalAssets/render_api/tests/test_tag_actor_names.py`.
"""

import argparse
import json
import os
import sys

REPORT_VERSION = 2

PLACEHOLDER = {"ok": False, "error": "run did not finish"}

ON_DISK_LINE = ("`after` is the live editor world. The verdict on what is ON DISK is the commandlet's, "
                "in a new process: UnrealEditor-Cmd.exe <project> -run=RsActorNames -Map=%s -Mode=check")

# The report's fields, in order. build_report refuses any other and fills these with defaults.
_REPORT_DEFAULTS = (
    ("report_version", REPORT_VERSION),
    ("ok", False),
    ("map", ""),
    ("action", "tag"),
    ("scope", ""),
    ("restamp", False),
    ("refused", ""),
    ("error", ""),
    ("levels", ()),
    ("loaded", None),
    ("packages_dirty_before", ()),
    ("before", None),
    ("tagged", 0),
    ("mark_written", False),
    ("mark_removed", False),
    ("packages_touched", ()),
    ("save_call_ok", None),
    ("packages_saved", ()),
    ("also_saved_with_map", ()),
    ("other_packages_dirty", ()),
    ("other_files_changed", ()),
    ("save_verified", None),
    ("after", None),
    ("on_disk", ""),
)


# ---------------------------------------------------------------------------
# Pure: arguments
# ---------------------------------------------------------------------------

class ArgumentError(ValueError):
    """The command line does not say what to do. Never a SystemExit: inside the editor that is
    one more logged error and a process that stays open."""


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ArgumentError("%s. %s" % (message, self.format_usage().strip()))


def parse_args(argv):
    """`--scope exported|all|class:<Name> [--restamp] [--unmark] --report <file>` -> a dict with
    scope, restamp, unmark, report. Raises ArgumentError. `--report` is required: the report is
    the only way a caller learns what happened. `selection` is refused (a headless editor has
    none); any other scope is the library's to judge, so a typo is refused THERE, with the
    audit's own words, and nothing is tagged."""
    parser = _Parser(prog="tag_actor_names.py", add_help=False, allow_abbrev=False)
    parser.add_argument("--scope", default="")
    parser.add_argument("--restamp", action="store_true")
    parser.add_argument("--unmark", action="store_true")
    parser.add_argument("--report", default="")
    seen = [a.split("=", 1)[0] for a in argv if a.startswith("--")]
    for flag in ("--scope", "--restamp", "--unmark", "--report"):
        if seen.count(flag) > 1:
            raise ArgumentError("%s is given more than once" % flag)
    args = parser.parse_args(list(argv))
    scope = args.scope.strip()
    if scope.lower() == "selection":
        raise ArgumentError("scope 'selection' needs an editor with something selected: use exported, all or class:<ClassName>")
    if args.unmark and args.restamp:
        raise ArgumentError("--restamp goes with a tag, not with --unmark")
    if args.unmark and "--scope" in seen:
        raise ArgumentError("--scope goes with a tag, not with --unmark (which only removes the level's mark)")
    if not args.report.strip():
        raise ArgumentError("--report <file> is required: the editor's exit status says nothing, the report is the answer")
    return {"scope": scope, "restamp": args.restamp, "unmark": args.unmark, "report": args.report.strip()}


def find_report_arg(argv):
    """The value of `--report`, read without judging anything else: a run whose arguments do not
    parse still owes its caller a report."""
    for i, arg in enumerate(argv):
        if arg == "--report" and i + 1 < len(argv):
            return argv[i + 1].strip()
        if arg.startswith("--report="):
            return arg.split("=", 1)[1].strip()
    return ""


# ---------------------------------------------------------------------------
# Pure: packages and files
# ---------------------------------------------------------------------------

def _norm(path):
    return path.replace("\\", "/")


def split_package(package_name):
    """'/Game/Maps/A' -> ('Game', 'Maps/A'). Raises ValueError for anything else."""
    parts = package_name.split("/")
    if len(parts) < 3 or parts[0] != "" or not parts[1] or not parts[-1]:
        raise ValueError("not a long package name: %r" % (package_name,))
    return parts[1], "/".join(parts[2:])


def content_root_of(map_file, map_package):
    """The Content directory a map's package is mounted on, from the map's own file:
    ('D:/P/Content/Maps/A.umap', '/Game/Maps/A') -> 'D:/P/Content'. None when the file is not
    where the package name says (an unsaved map, a path that was redirected)."""
    _, rel = split_package(map_package)
    stem, _ext = os.path.splitext(_norm(map_file))
    if not stem.lower().endswith("/" + rel.lower()):
        return None
    return stem[: len(stem) - len(rel) - 1]


def package_file_candidates(content_root, package_name):
    """Where a package of that mount is on disk: a map or an asset."""
    _, rel = split_package(package_name)
    base = "%s/%s" % (_norm(content_root), rel)
    return [base + ".umap", base + ".uasset"]


def level_watch(content_root, map_package):
    """What on disk IS a level: (files, directories). Its map file, the conventional place of a
    separate built-data package (watched so that one nobody announced is still seen), and the
    one-file-per-actor and one-file-per-object folders."""
    _, rel = split_package(map_package)
    root = _norm(content_root)
    files = ["%s/%s.umap" % (root, rel), "%s/%s_BuiltData.uasset" % (root, rel)]
    dirs = ["%s/__ExternalActors__/%s" % (root, rel), "%s/__ExternalObjects__/%s" % (root, rel)]
    return files, dirs


def packages_of_level(package_names, level_packages):
    """Those of package_names that belong to the level: one of its maps, or a one-file-per-actor /
    one-file-per-object package of one of them. Sorted."""
    prefixes = []
    for level in level_packages:
        mount, rel = split_package(level)
        prefixes.append(("/%s/__ExternalActors__/%s/" % (mount, rel)).lower())
        prefixes.append(("/%s/__ExternalObjects__/%s/" % (mount, rel)).lower())
    levels = set(p.lower() for p in level_packages)
    return sorted(p for p in package_names
                  if p.lower() in levels or any(p.lower().startswith(prefix) for prefix in prefixes))


def snapshot(files, dirs):
    """{path: [mtime_ns, size]} of every listed file that exists and every file under the
    listed directories."""
    out = {}
    paths = [f for f in files if os.path.isfile(f)]
    for d in dirs:
        for folder, _subdirs, names in os.walk(d):
            paths.extend(os.path.join(folder, n) for n in names)
    for p in paths:
        st = os.stat(p)
        out[_norm(p)] = [st.st_mtime_ns, st.st_size]
    return out


def compare_snapshots(before, after):
    """What moved between two snapshots: {'changed', 'added', 'removed'}, each sorted. Changed:
    the mtime or the size differs."""
    return {
        "changed": sorted(p for p in after if p in before and after[p] != before[p]),
        "added": sorted(p for p in after if p not in before),
        "removed": sorted(p for p in before if p not in after),
    }


def verify_save(touched_files, before, after, dirty_after, dirty_before=(), built_data=()):
    """Did the save write exactly what it was asked to?

    touched_files: {package name: its file, or None when the file could not be located}.
    before / after: snapshots around the save. dirty_after: names of the packages the editor
    still calls dirty afterwards; dirty_before: those it already called dirty before the tag.
    built_data: [(map package, built-data package, its file or None)] — the separate built-data
    package of each touched map, which the editor's map save writes with the map whether it
    changed or not: EXPECTED, listed apart, never a failure.

    Returns (packages_saved, also_saved_with_map, other_packages_dirty, other_files_changed,
    verified). A touched package is saved when its file's mtime moved AND it is no longer dirty.
    Verified: every touched package saved, no file of the level changed that is neither a touched
    package nor its map's built data, and no package is dirty that was not already dirty before
    the tag."""
    moved = compare_snapshots(before, after)
    moved_files = set(_norm(p).lower() for p in moved["changed"] + moved["added"])
    dirty_after = set(dirty_after)

    def sizes(path):
        norm = _norm(path) if path else None
        size_before = before.get(norm, [None, None])[1] if norm else None
        size_after = after.get(norm, [None, None])[1] if norm else None
        return size_before, size_after

    packages_saved, expected = [], set()
    for package in sorted(touched_files):
        path = touched_files[package]
        norm = _norm(path).lower() if path else None
        if norm:
            expected.add(norm)
        size_before, size_after = sizes(path)
        entry = {
            "package": package,
            "file": _norm(path) if path else "",
            "mtime_moved": bool(norm) and norm in moved_files,
            "still_dirty": package in dirty_after,
            "size_before": size_before,
            "size_after": size_after,
        }
        entry["saved"] = entry["mtime_moved"] and not entry["still_dirty"]
        packages_saved.append(entry)
    also_saved = []
    for map_package, package, path in built_data:
        norm = _norm(path).lower() if path else None
        if norm:
            expected.add(norm)
        size_before, size_after = sizes(path)
        also_saved.append({"map": map_package, "package": package, "file": _norm(path) if path else "",
                           "mtime_moved": bool(norm) and norm in moved_files,
                           "size_before": size_before, "size_after": size_after})
    other_files = sorted(
        "%s (%s)" % (p, kind)
        for kind in ("changed", "added", "removed")
        for p in moved[kind]
        if _norm(p).lower() not in expected)
    expected_dirty = set(touched_files) | set(package for _map, package, _path in built_data)
    other_dirty = sorted(dirty_after - expected_dirty)
    newly_dirty = [p for p in other_dirty if p not in set(dirty_before)]
    verified = all(e["saved"] for e in packages_saved) and not other_files and not newly_dirty
    return packages_saved, also_saved, other_dirty, other_files, verified


def build_report(**fields):
    """The report, with every field present and in order. An unknown field is a bug here, not a
    new field of the report."""
    unknown = sorted(set(fields) - set(k for k, _ in _REPORT_DEFAULTS))
    if unknown:
        raise KeyError("not fields of the report: %s" % ", ".join(unknown))
    report = {}
    for key, default in _REPORT_DEFAULTS:
        value = fields.get(key, default)
        report[key] = list(value) if isinstance(value, tuple) else value
    report["ok"] = (not report["refused"] and not report["error"]
                    and (report["save_verified"] is True or (report["save_verified"] is None and not report["packages_touched"]
                                                             and report["after"] is not None)))
    return report


def write_report(path, report):
    folder = os.path.dirname(path)
    if folder:
        os.makedirs(folder, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        json.dump(report, handle, indent=2)
        handle.write("\n")


def prepare_report(path):
    """Prove the report's path BEFORE anything is changed: write the placeholder there, over a
    report left by an earlier run. Returns "" when it is in place, else why not. A READ-ONLY file
    at that path is never replaced — somebody made it so. With the placeholder written, a run
    that dies leaves `"ok": false, "error": "run did not finish"` and not an earlier run's `ok`."""
    if not path:
        return "no report file was named: the report is the only way to learn what a run did"
    if os.path.exists(path) and not os.access(path, os.W_OK):
        return "the report file %s exists and is read-only: it is not replaced" % path
    try:
        write_report(path, dict(PLACEHOLDER))
    except OSError as failed:
        return "the report file %s cannot be written (%s)" % (path, failed)
    return ""


# ---------------------------------------------------------------------------
# In the editor
# ---------------------------------------------------------------------------

def _log(message):
    import unreal
    unreal.log("[ActorNames] tag_actor_names: %s" % message)


def _dirty_package_names():
    import unreal
    utils = unreal.EditorLoadingAndSavingUtils
    return sorted(set(p.get_name() for p in list(utils.get_dirty_map_packages()) + list(utils.get_dirty_content_packages())))


def _load_everything(world):
    """Ask the editor to load every actor of a partitioned level. Returns (partitioned, number of
    descriptors, why it could not). The library call keeps what it loaded loaded for as long as
    the level is open. It honours the editor's data-layer filters: an actor of a data layer that
    is not loaded in the editor stays unloaded, and the audit then still counts it.
    Ref: UWorldPartitionBlueprintLibrary::GetActorDescs / LoadActors (Engine, WorldPartition);
    IWorldPartitionActorLoaderInterface (WorldPartitionActorLoaderInterface.cpp:123-126, 251-264)."""
    import unreal
    settings = world.get_world_settings()
    if settings is None or settings.get_editor_property("world_partition") is None:
        return False, 0, ""
    descs = unreal.WorldPartitionBlueprintLibrary.get_actor_descs()
    if descs is None:
        # NOT "no descriptors": a failed query would otherwise load nothing and tag a part.
        return True, 0, "the editor did not return the actor descriptors of this partitioned level"
    unreal.WorldPartitionBlueprintLibrary.load_actors([d.guid for d in descs])
    return True, len(descs), ""


def _run(scope, restamp, unmark, fields):
    """The steps. Fills `fields` as it goes, so that whatever stops it, the report says how far it
    got. Returns nothing."""
    import unreal
    lib = unreal.RsActorNameLibrary
    world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
    if world is None:
        fields["refused"] = "the editor has no level open"
        return
    map_package = world.get_path_name().split(".")[0]
    fields["map"] = map_package
    fields["on_disk"] = ON_DISK_LINE % map_package

    # The whole level in memory, or nothing is tagged.
    not_loaded_before = json.loads(lib.audit_actor_names(world, scope, restamp)).get("not_loaded", 0)
    partitioned, descs, load_failure = _load_everything(world)
    before = json.loads(lib.audit_actor_names(world, scope, restamp))
    fields["loaded"] = {"partitioned": partitioned, "actor_descs": descs,
                        "not_loaded_before": not_loaded_before, "not_loaded_after": before.get("not_loaded", 0)}
    fields["before"] = before
    if load_failure:
        fields["refused"] = "%s. Nothing is changed or saved" % load_failure
        return

    # Where the level is on disk. The plugin's audit says which maps it is made of — the
    # persistent level and its loaded sublevels, hidden ones included, and not the levels of
    # level instances — and each map's own file says which Content directory it is mounted on.
    levels = list(before.get("levels", []))
    fields["levels"] = levels
    files, dirs, roots = [], [], {}
    for level in levels:
        root = content_root_of(level["file"], level["package"]) if level.get("file") else None
        if root is None:
            fields["refused"] = ("the level %s has no file on disk where its package name says (%r): save it "
                                 "in the editor first" % (level["package"], level.get("file", "")))
            return
        roots[split_package(level["package"])[0]] = root
        level_files, level_dirs = level_watch(root, level["package"])
        files += level_files
        dirs += level_dirs
    if not levels:
        fields["refused"] = "the plugin's audit named no map of this level: nothing is changed or saved"
        return

    if before.get("dropped_sublevels"):
        # The editor dropped the reference when it loaded the level; ANY save of the map now —
        # a tag's or an unmark's — would write the level without it.
        fields["refused"] = ("the level lists streaming sublevel(s) whose map file was missing when it was opened: "
                             "%s. The editor dropped them from the level, and a save would write the level without "
                             "them. Nothing is changed or saved" % ", ".join(before["dropped_sublevels"]))
        return
    if not unmark and before.get("not_loaded", 0) > 0:
        fields["refused"] = ("%d streaming sublevel(s) and %d actor(s) of the level are still not loaded after the "
                             "editor was asked to load everything (on a partitioned level: actors of a data layer "
                             "that is not loaded in the editor): names cannot be compared against them. Nothing is "
                             "tagged" % (before.get("not_loaded_sublevels", 0), before.get("not_loaded_actors", 0)))
        return

    # Already dirty? Then this run would save changes that are not its own (the editor's map
    # save writes every dirty actor file of the map), and could report a level clean whose disk
    # is not.
    dirty_before = _dirty_package_names()
    fields["packages_dirty_before"] = dirty_before
    dirty_of_level = packages_of_level(dirty_before, [level["package"] for level in levels])
    if dirty_of_level:
        fields["refused"] = ("the level already has unsaved changes (%s): save or discard your changes first. "
                             "Nothing is tagged or saved" % ", ".join(dirty_of_level))
        return

    if unmark:
        result = json.loads(lib.unmark_level(world))
        fields["mark_removed"] = bool(result.get("removed"))
    else:
        result = json.loads(lib.tag_actor_names(world, scope, restamp))
        fields["before"] = {k: v for k, v in result.items()
                            if k not in ("refused", "tagged", "mark_written", "packages_touched", "built_data")}
        fields["tagged"] = result.get("tagged", 0)
        fields["mark_written"] = bool(result.get("mark_written"))
    if result.get("refused"):
        fields["refused"] = result["refused"]
        return
    touched = list(result.get("packages_touched", []))
    fields["packages_touched"] = touched

    if touched:
        # EXACTLY these, through the editor's own save. Never "everything that is dirty".
        def file_of(name):
            mount = split_package(name)[0]
            candidates = package_file_candidates(roots[mount], name) if mount in roots else []
            return next((c for c in candidates if os.path.isfile(c)), None)

        packages, touched_files = [], {}
        for name in touched:
            package = unreal.find_package(name)
            if package is None:
                fields["error"] = "the package %s was changed and the editor no longer has it: nothing is saved" % name
                return
            packages.append(package)
            touched_files[name] = file_of(name)
        # A touched map's separate built-data package is written with it by the editor's save.
        # The library names it; its file is watched like the level's own.
        built_data = [(entry["map"], entry["package"], file_of(entry["package"])) for entry in result.get("built_data", [])]
        files += [path for _map, _package, path in built_data if path]
        # Tagging changed memory, not the disk: this is still the disk as it was before the run.
        snapshot_before = snapshot(files, dirs)
        fields["save_call_ok"] = bool(unreal.EditorLoadingAndSavingUtils.save_packages(packages, False))
        saved, also_saved, other_dirty, other_files, verified = verify_save(
            touched_files, snapshot_before, snapshot(files, dirs), _dirty_package_names(), dirty_before, built_data)
        fields["packages_saved"] = saved
        fields["also_saved_with_map"] = also_saved
        fields["other_packages_dirty"] = other_dirty
        fields["other_files_changed"] = other_files
        fields["save_verified"] = bool(verified and fields["save_call_ok"])

    fields["after"] = json.loads(lib.audit_actor_names(world, scope, restamp))


def run(scope="", restamp=False, unmark=False, report="", quit_editor=False):
    """Tag (or, with unmark=True, unmark) the level the editor has open, save what that changed,
    write the report to `report` (required) and return it as a dict. Never raises for what went
    wrong in the level or the save: the report says it. In an open editor it does not quit, and
    it leaves every actor of a partitioned level loaded."""
    fields = {"action": "unmark" if unmark else "tag", "scope": scope, "restamp": bool(restamp)}
    try:
        no_report = prepare_report(report)
        if no_report:
            # Nothing is changed by a run that cannot say what it did.
            fields["refused"] = "%s. Nothing is changed or saved" % no_report
            report = ""
        else:
            try:
                _run(scope, bool(restamp), bool(unmark), fields)
            except Exception:
                import traceback
                fields["error"] = traceback.format_exc()
        result = build_report(**fields)
        if report:
            write_report(report, result)
        after = result["after"] or {}
        _log("%s %s: ok=%s, tagged %d, saved %d of %d package(s), after: %s%s%s" % (
            result["action"], result["map"], result["ok"], result["tagged"],
            sum(1 for e in result["packages_saved"] if e["saved"]), len(result["packages_touched"]),
            after.get("verdict", "no audit"),
            (" — REFUSED: %s" % result["refused"]) if result["refused"] else "",
            (" — ERROR: %s" % result["error"]) if result["error"] else ""))
    finally:
        if quit_editor:
            import unreal
            unreal.SystemLibrary.quit_editor()
    return result


def main(argv):
    """The headless entry: `-ExecutePythonScript="<this file> <arguments>"`. In an unattended
    editor it ends by telling the editor to quit, whatever happened: `-ExecutePythonScript` ends
    the process by itself, but the same file run through `-ExecCmds="py ..."` does not, and an
    exception is only logged by the Python plugin. In an editor somebody is using, it does not."""
    import unreal
    try:
        args = parse_args(argv)
    except ArgumentError as bad:
        report = find_report_arg(argv)
        try:
            if report and not prepare_report(report):
                write_report(report, build_report(refused="arguments: %s" % bad))
            unreal.log_error("[ActorNames] tag_actor_names: %s" % bad)
        finally:
            if unreal.SystemLibrary.is_unattended():
                unreal.SystemLibrary.quit_editor()
        return None
    return run(args["scope"], args["restamp"], args["unmark"], args["report"], quit_editor=unreal.SystemLibrary.is_unattended())


if __name__ == "__main__":
    main(sys.argv[1:])
