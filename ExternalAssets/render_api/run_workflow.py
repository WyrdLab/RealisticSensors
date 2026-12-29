#!/usr/bin/env python3
"""RealisticSensors Sequence & Render Launcher: build and render a Level Sequence from a JSON config.

run_workflow.py validates the config, launches the editor with sequence.py, watches it, and judges
the run: its exit code is the run's verdict (finish_run). In log_dir it writes workflow.log
(the editor's output), launch.stamp, and timing.json; sequence.py writes render_result.json there.

Lives in:  <Project>/Plugins/RealisticSensors/ExternalAssets/render_api/
Called by: any project with a JSON config file.

    python <plugin_path>/run_workflow.py <config.json>

Workflow settings live in the config's optional "workflow" block:

    {
        "workflow": {
            "ue_path":       "<drive>:/<folder>/UE_5.9",
            "ue_path_win":   "<drive>:/<folder>/UE_5.9",
            "ue_path_linux": "/<folder>/UE_5.9",
            "render":        true,
            "show_editor":   true,
            "log_dir":       "Saved/RealisticSensors",
            "exec_cmds":     ["r.ForceLOD 0", "foliage.ForceLOD 0"],
            "extra_args":    ["-ddc=NoZenLocalFallback"]
        },
        "sequence_settings": { ... }
    }

Every field is optional (sensible defaults apply).

extra_args -- raw UE command-line switches (not -ExecCmds console commands), inserted
before -ExecCmds. Needed for anything UE reads before the console/RHI exist, e.g.
-ddc=<GraphName> to pick a DerivedDataCache backend graph: read cvars like
r.GPUCrashDebugging or r.RayTracing are ECVF_ReadOnly and only take from ini/cmdline,
never from exec_cmds (those run after boot and UE logs "is read only!" and ignores
them). -ddc=NoZenLocalFallback works around a ZenLocal auto-launch readiness check
that hardcodes the IPv6 loopback address; on hosts where IPv6 is disabled at the
kernel level (e.g. via sysctl, common in hardened environments), that check always
times out, ZenLocal never comes up, and the Local disk cache falls back to
DeleteOnly -- leaving zero writable DDC nodes, which is a startup fatal error.

ue_path resolution (first match wins):
    1. --ue-path CLI flag                            (overrides everything)
    2. ue_path_win / ue_path_linux  (config)         (platform-specific)
    3. ue_path                      (config)          (universal fallback)
    4. UE_ROOT environment variable                  (the engine's folder)
    5. The registry and the launcher's list          (Windows)
    6. The launcher's default folder                 (Windows: %ProgramW6432% or %ProgramFiles%)
Of 4 to 6 only an engine whose Build.version is the version the .uproject's EngineAssociation names
is taken: other tools set UE_ROOT to their own engine, and it once launched a 5.7 build against a 5.8
project. A UE_ROOT that is passed over is named in one line; when nothing matches the run is refused.
An EngineAssociation that is no version (a GUID, MyStudioEngine) is a custom build: the registry's
entry for that name, else UE_ROOT as it is.

CLI flags override config values for one-off runs.

Utilities:
    --generate-launcher DIR   Write a .bat (Windows) or .sh (Linux) shim
                              into DIR so users can double-click to run.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import re
import shutil
import stat
import subprocess
import sys
import time
from pathlib import Path

# dilation_map.py sits beside this file. Run as a script, that directory is
# already sys.path[0]; a test that loads this module by path has no such entry.
_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))
from dilation_map import DEFAULT_FPS, DEFAULT_LENGTH_SECONDS, DilationMap, playback_end_frame  # noqa: E402

# ── Platform detection ───────────────────────────────────────────────────────
# render_api is a Windows-run tool (owner decision 2026-07-06): run_workflow.py is
# invoked from native Windows Python. IS_WINDOWS drives engine-binary / ue_path
# selection accordingly.
IS_WINDOWS = platform.system() == "Windows"
IS_LINUX   = platform.system() == "Linux"


# ── Defaults ─────────────────────────────────────────────────────────────────
# Note: ue_path is intentionally NOT defaulted here. It is resolved in main() so the
# .uproject's EngineAssociation can say which engine is right (see resolution order
# in the module docstring). Hardcoding an engine version here is what broke 5.6→5.7.
DEFAULTS: dict[str, object] = {
    "render":      True,
    "show_editor": True,
    "log_dir":     "Saved/RealisticSensors",
    "exec_cmds":   [],  # console commands run at editor startup, before sequence.py
    "extra_args":  [],  # raw UE command-line switches, e.g. "-ddc=NoZenLocalFallback"
}


# ── Path discovery ───────────────────────────────────────────────────────────
def _unc_to_local_drive(path: Path) -> Path:
    r"""Windows: Convert UNC path to local drive letter if a mapping exists.

    When Python's Path.resolve() is called on a directory that's both a local drive
    (D:\...) and a network share (\\server\share\...), it may return the UNC path.
    Unreal Engine doesn't handle UNC paths properly when invoked from a local drive,
    so we need to convert back to the local drive letter.

    Strategy: Check if cwd() uses a drive letter, and if its resolved form matches
    the given path's UNC prefix. If so, reconstruct using the drive letter.
    """
    if not IS_WINDOWS:
        return path

    # Check if this is a UNC path (starts with \\)
    path_str = str(path)
    if not path_str.startswith("\\\\"):
        return path

    # Get current working directory before and after resolve
    cwd_local = Path.cwd()
    cwd_resolved = cwd_local.resolve()

    # If cwd is on a drive letter and resolves to UNC
    cwd_local_str = str(cwd_local)
    if len(cwd_local_str) >= 2 and cwd_local_str[1] == ":":
        # Check if the given path is under the same UNC root as cwd
        cwd_unc_str = str(cwd_resolved)
        if path_str.startswith(cwd_unc_str):
            # Convert: replace the UNC prefix with the drive letter
            relative_part = path_str[len(cwd_unc_str):]
            relative_part = relative_part.removeprefix("\\")
            return Path(cwd_local_str) / relative_part

        # More general case: check if UNC path shares the same server/share
        try:
            # Extract drive letter from cwd
            drive_letter = cwd_local_str[:2]  # e.g., "D:"
            # Try to make the path relative to the resolved cwd's UNC root
            relative = path.relative_to(cwd_resolved)
            return Path(drive_letter) / relative
        except (ValueError, OSError):
            pass

    return path


def _ue_editor_binary(ue_path: Path) -> Path:
    """Return the editor executable for the current platform."""
    if IS_WINDOWS:
        return ue_path / "Engine" / "Binaries" / "Win64" / "UnrealEditor.exe"
    return ue_path / "Engine" / "Binaries" / "Linux" / "UnrealEditor"


def find_project() -> tuple[Path, Path]:
    """Locate the project directory and its .uproject — independent of any UE path.

    Expected layout:
        <Project>/
            Plugins/
                RealisticSensors/              ← plugin_dir
                    ExternalAssets/
                        render_api/            ← script_dir
                            run_workflow.py
                            sequence.py
                            validate_json.py
            <ProjectName>.uproject

    Exits (sys.exit, with an ERROR message) when the project folder holds no .uproject.

    Returns
    -------
    tuple[Path, Path]
        (project_dir, the .uproject): the first one the folder's glob lists.
    """
    script_dir  = Path(__file__).resolve().parent
    plugin_dir  = (script_dir / ".." / "..").resolve()
    project_dir = (plugin_dir / ".." / "..").resolve()

    # Windows: If resolve() converted a local drive path to UNC, convert it back.
    # UE doesn't handle UNC paths properly when invoked from a local drive.
    if IS_WINDOWS:
        project_dir = _unc_to_local_drive(project_dir)

    uproject_files = list(project_dir.glob("*.uproject"))
    if not uproject_files:
        sys.exit(f"ERROR: No .uproject found in {project_dir}")
    return project_dir, uproject_files[0]


def _registry_value(hive: str, key: str, name: str) -> str | None:
    """Return a string value of the Windows registry; None when there is none, or not on Windows."""
    try:
        import winreg
    except ImportError:
        return None
    try:
        with winreg.OpenKey(getattr(winreg, hive), key) as opened:
            return str(winreg.QueryValueEx(opened, name)[0])
    except OSError:
        return None


def _launcher_list_folder(version: str) -> str | None:
    """Return the folder the Epic Games Launcher's list of installs has for an engine version."""
    try:
        with open(Path(os.environ["ProgramData"]) / "Epic" / "UnrealEngineLauncher" / "LauncherInstalled.dat",
                  encoding="utf-8-sig") as f:
            installs = json.load(f)["InstallationList"]
        return next((i["InstallLocation"] for i in installs if i["AppName"] == f"UE_{version}"), None)
    except (OSError, ValueError, KeyError, TypeError):
        return None


_BUILDS_KEY = r"SOFTWARE\Epic Games\Unreal Engine\Builds"


def _installed_engines(version: str) -> list[tuple[str, str | None]]:
    """Return where this computer may have an engine version, in the order to try: (the place, its folder or None)."""
    if not IS_WINDOWS:
        return []
    launcher_key = rf"SOFTWARE\EpicGames\Unreal Engine\{version}"
    places = [("the registry (HKLM)", _registry_value("HKEY_LOCAL_MACHINE", launcher_key, "InstalledDirectory")),
              ("the registry (HKCU)", _registry_value("HKEY_CURRENT_USER", launcher_key, "InstalledDirectory")),
              ("the registry (HKCU, Builds)", _registry_value("HKEY_CURRENT_USER", _BUILDS_KEY, version)),
              ("the launcher's list", _launcher_list_folder(version))]
    for variable in ("ProgramW6432", "ProgramFiles"):
        base = os.getenv(variable)
        places.append((f"the launcher's default folder (%{variable}%)",
                       str(Path(base) / "Epic Games" / f"UE_{version}") if base else None))
    return places


def _engine_version(folder: str) -> str | None:
    """Return the version ("5.9") an engine folder's Build.version states; None when the folder is no engine's."""
    try:
        with open(Path(folder) / "Engine" / "Build" / "Build.version", encoding="utf-8-sig") as f:
            version = json.load(f)
        return f"{version['MajorVersion']}.{version['MinorVersion']}"
    except (OSError, ValueError, KeyError, TypeError):
        return None


def _engine_association(uproject_file: Path) -> str:
    """Return the .uproject's EngineAssociation, "" when it has none; exits when the file cannot be read."""
    try:
        # Bytes, not text: json.loads then finds the encoding itself, UTF-8 or UTF-16, with a byte order mark or without.
        return str(json.loads(uproject_file.read_bytes()).get("EngineAssociation") or "").strip()
    except (OSError, ValueError, AttributeError) as e:
        sys.exit(f"ERROR: cannot read {uproject_file}, which says which engine the project is for: {e}")


def find_engine(uproject_file: Path) -> str:
    """Find the engine of a project whose config names none.

    The .uproject's EngineAssociation is the one place that says which engine is right, so an engine
    upgrade needs no change to any config. A version ("5.9") is looked for in UE_ROOT, the registry, the
    launcher's list and the launcher's default folder, and only an engine whose own Build.version says that
    version is taken. Any other name is a custom build: the registry's entry for it, else UE_ROOT as it is.
    Prints one line when UE_ROOT is passed over, or taken without its version being checked.

    Exits (sys.exit, with an ERROR message that names every place) when no engine matches, or when the
    .uproject cannot be read.

    Parameters
    ----------
    uproject_file : Path
        The project's .uproject.

    Returns
    -------
    str
        The engine's folder, the one that holds Engine/.
    """
    association = _engine_association(uproject_file)
    want = association if re.fullmatch(r"[0-9]+\.[0-9]+", association) else None
    root = os.getenv("UE_ROOT")

    def describe(folder: str | None) -> str:
        if not folder:
            return "none"
        got = _engine_version(folder)
        return f"{folder} (Unreal {got})" if got else f"{folder} (not an engine folder)"

    if want:
        needs = f"{uproject_file.name} is for Unreal {want}"
        if root and _engine_version(root) == want:
            return root
        places = _installed_engines(want)
    else:
        needs = f"{uproject_file.name} is for the custom build '{association}'" if association \
            else f"{uproject_file.name} names no engine"
        places = [("the registry (HKCU, Builds)", _registry_value("HKEY_CURRENT_USER", _BUILDS_KEY, association))] \
            if association else []
    for place, folder in places:
        got = _engine_version(folder) if folder else None
        if folder and got and (want is None or got == want):
            if root:
                print(f"[engine] UE_ROOT={describe(root)} is passed over: {needs}. Taking {folder}, from {place}")
            return folder
    if want is None and root and _engine_version(root):
        print(f"[engine] taking UE_ROOT={describe(root)}: {needs}, so its version could not be checked")
        return root

    looked_at = "\n".join(f"       - {place}: {describe(folder)}" for place, folder in [("UE_ROOT", root), *places])
    sys.exit(f"ERROR: Could not determine the Unreal Engine path: {needs}. Looked at:\n{looked_at}\n"
             "       Install that engine, or name its folder (the one that holds Engine/) with UE_ROOT, --ue-path or\n"
             "       workflow.ue_path (or ue_path_win / ue_path_linux) in your config.")


def discover_paths(ue_path: Path, project_dir: Path, project_file: Path):
    """Collect the paths a run uses.

    Parameters
    ----------
    ue_path : Path
        The engine install's root.
    project_dir : Path
        The project's folder.
    project_file : Path
        The project's .uproject.

    Returns
    -------
    dict
        script_dir (render_api), project_dir, project_file, ue_editor (this platform's editor
        binary), sequence_py.
    """
    script_dir = Path(__file__).resolve().parent
    return {
        "script_dir":       script_dir,
        "project_dir":      project_dir,
        "project_file":     project_file,
        "ue_editor":        _ue_editor_binary(ue_path),
        "sequence_py":      script_dir / "sequence.py",
    }


# ── Config loading ───────────────────────────────────────────────────────────
def resolve_config(raw: str) -> Path:
    """Resolve the config path: absolute paths pass through; relative paths resolve against cwd.

    Exits (sys.exit, with an ERROR message) when the file does not exist.

    Parameters
    ----------
    raw : str
        The path as given on the command line.

    Returns
    -------
    Path
        The resolved path.
    """
    p = Path(raw)
    if not p.is_absolute():
        p = Path.cwd() / p
    p = p.resolve()
    if not p.exists():
        sys.exit(f"ERROR: Config not found: {p}")
    return p


def load_workflow_settings(config_path: Path) -> dict:
    """Read the 'workflow' block from the JSON config, merged with defaults.

    ue_path resolution order (first match wins):
        1. ue_path_win / ue_path_linux  (platform-specific)
        2. ue_path                      (universal fallback)
    There is no built-in default: with neither, main looks for the engine that the .uproject's
    EngineAssociation names (find_engine).

    Parameters
    ----------
    config_path : Path
        The config file.

    Returns
    -------
    dict
        DEFAULTS updated with the block; this platform's ue_path_* (when given) is its ue_path,
        and both ue_path_* keys are removed.
    """
    with open(config_path, "r", encoding="utf-8") as f:
        data = json.load(f)
    settings = dict(DEFAULTS)
    settings.update(data.get("workflow", {}))

    # Resolve platform-specific ue_path
    platform_key = "ue_path_win" if IS_WINDOWS else "ue_path_linux"
    if platform_key in settings:
        settings["ue_path"] = settings[platform_key]

    # Clean up platform keys — downstream code only sees "ue_path"
    settings.pop("ue_path_win", None)
    settings.pop("ue_path_linux", None)

    return settings


def apply_cli_overrides(settings: dict, args: argparse.Namespace) -> dict:
    """Apply the CLI flags, which take precedence over config values.

    Parameters
    ----------
    settings : dict
        load_workflow_settings' dict; changed in place.
    args : argparse.Namespace
        The parsed command line (--ue-path, --no-render, --no-editor).

    Returns
    -------
    dict
        `settings`.
    """
    if args.ue_path is not None:
        settings["ue_path"] = args.ue_path
    if args.no_render:
        settings["render"] = False
    if args.no_editor:
        settings["show_editor"] = False
    return settings


# ── Log path ─────────────────────────────────────────────────────────────────
def resolve_logfile(project_dir: Path, log_dir_setting: str) -> Path:
    """Put the log in the project tree (not the plugin tree).

    log_dir can be relative (resolved against project root) or absolute.
    Defaults to <Project>/Saved/RealisticSensors/workflow.log. The folder is created.

    Parameters
    ----------
    project_dir : Path
        The project's folder.
    log_dir_setting : str
        The workflow block's log_dir.

    Returns
    -------
    Path
        <log_dir>/workflow.log.
    """
    log_dir = Path(log_dir_setting)
    if not log_dir.is_absolute():
        log_dir = project_dir / log_dir
    log_dir.mkdir(parents=True, exist_ok=True)
    return log_dir / "workflow.log"


# ── Validation ───────────────────────────────────────────────────────────────
def validate_config(validate_script: Path, config: Path) -> None:
    """Run validate_json.py on the config with this interpreter, and stop the run if it fails.

    Exits (sys.exit, with an "Aborting" message) on a nonzero exit; the validator has printed the
    errors.

    Parameters
    ----------
    validate_script : Path
        validate_json.py.
    config : Path
        The config file.
    """
    print("Validating config...")
    result = subprocess.run([sys.executable, str(validate_script), str(config)])
    if result.returncode != 0:
        sys.exit("\n*** Aborting: fix the config errors above ***")
    print("Config OK.\n")


# ── Command builder ──────────────────────────────────────────────────────────
def build_command(paths: dict, config: Path, settings: dict, result_file: Path | None = None,
                  posix: bool = (os.name == "posix")) -> str | list[str]:
    """Build the UE launch command: a raw string on Windows, an argv list on POSIX.

    Windows needs exactly one layer of double-quotes around the -ExecCmds value or
    UE silently ignores the command; the string reaches CreateProcess verbatim (see
    launch()). On POSIX an argv list goes straight to execve, so -ExecCmds is ONE
    unquoted element — literal quotes there would reach UE as part of the value.
    When result_file is given, sequence.py is told where to write its render-result
    sentinel (read back by evaluate_result).

    Parameters
    ----------
    paths : dict
        discover_paths' dict (ue_editor, project_file, sequence_py).
    config : Path
        The config file.
    settings : dict
        The run's settings (render, show_editor, exec_cmds, extra_args).
    result_file : Path | None
        Where sequence.py writes its result, or None for nowhere.
    posix : bool
        Build an argv list (POSIX) rather than a Windows command string.

    Returns
    -------
    str | list[str]
        The command.

    Raises
    ------
    ValueError
        If the sequence.py, config or result_file path holds a space or a comma.
    """
    render_flag = " --render" if settings["render"] else ""
    result_flag = f" --result-file {result_file}" if result_file else ""
    # UE splits -ExecCmds on commas and the py command's args on WHITESPACE, and no
    # quoting layer exists inside the value on either platform — so the script,
    # config, and result paths must be comma-free AND space-free. A clone under
    # "Unreal Projects" broke exactly this way (2026-07-30); fail loudly, not in UE.
    for label, p in (("sequence_py", paths["sequence_py"]), ("config", config),
                     ("result_file", result_file or "")):
        if " " in str(p) or "," in str(p):
            raise ValueError(
                f"{label} path {p!r} contains a space or comma — UE's -ExecCmds "
                "parser cannot quote these; relocate to a space/comma-free path")
    py_cmd = f"py {paths['sequence_py']} {config}{render_flag}{result_flag}"
    exec_cmds = ", ".join([*settings.get("exec_cmds", []), py_cmd])

    flags = ["-stdout", "-fullstdoutlogoutput", "-unattended", "-nosplash"]
    if not settings["show_editor"]:
        flags.append("-RenderOffscreen")

    if posix:
        return [str(paths["ue_editor"]), str(paths["project_file"]),
                *flags, f"-ExecCmds={exec_cmds}", *settings.get("extra_args", [])]
    return " ".join([f'"{paths["ue_editor"]}"', f'"{paths["project_file"]}"',
                     *flags, f'-ExecCmds="{exec_cmds}"', *settings.get("extra_args", [])])


# ── Result sentinel ──────────────────────────────────────────────────────────
def _as_count(value) -> int:
    """Read a result file's count: a non-negative int, else 0 (true is not 1)."""
    return value if isinstance(value, int) and not isinstance(value, bool) and value >= 0 else 0


def _end_findings(end) -> tuple[list, list]:
    """Collect the unnamed and the shared entries of every report in a result file's `actor_names_end`.

    (sequence.py, actor_names.end_result_fields) -> (the unnamed entries, the shared entries), the plugin's objects as they are. Anything
    that is not such a report or entry is passed over: ([], []) for no judgement.
    """
    reports = end.get("reports") if isinstance(end, dict) else None
    reports = [r for r in reports if isinstance(r, dict)] if isinstance(reports, list) else []
    def entries(key):
        return [e for r in reports if isinstance(r.get(key), list) for e in r[key] if isinstance(e, dict)]
    return entries("unnamed"), entries("shared")


def _listed_names(entries, limit: int = 10, lead: str = ": ", tail: str = "") -> str:
    """Format a report's `unnamed` entries for a one-line message.

    The plugin's {"name", "problems", "spawned", "reason", ...} objects: the first `limit` as 'name' (problems; created at runtime) or
    'name' (problems; reason), then how many more there are. "" for none; an entry without a name is
    passed over.
    """
    names = []
    for e in entries:
        if not (isinstance(e.get("name"), str) and e["name"]):
            continue
        reason = e.get("reason") if isinstance(e.get("reason"), str) else ""
        where = "; created at runtime" if e.get("spawned") is True else (("; " + reason) if reason else "")
        names.append("'%s' (%s%s)" % (e["name"], e.get("problems") or "?", where))
    if not names:
        return ""
    more = len(names) - limit
    return lead + ", ".join(names[:limit]) + (f", and {more} more listed" if more > 0 else "") + tail


def _listed_shared(entries, limit: int = 10, lead: str = ": ", tail: str = "") -> str:
    """Format a report's `shared` entries for a one-line message.

    {"name", "namespace", "actor_count", "actors", ...} as 'name' (N objects in <namespace>). ""
    for none.
    """
    names = ["'%s' (%s objects in %s)" % (e["name"], _as_count(e.get("actor_count")) or "?", e.get("namespace") or "?")
             for e in entries if isinstance(e.get("name"), str) and e["name"]]
    if not names:
        return ""
    more = len(names) - limit
    return lead + ", ".join(names[:limit]) + (f", and {more} more listed" if more > 0 else "") + tail


# What to do about each finding of the end-of-render judgement (sequence.py, actor_names.py): (in a
# success message, in a failure message).
_END_REMEDIES = {
    "spawned": ("name the actors created at runtime with Set RS Name in the Blueprint that creates them",
                "Name the actors created at runtime with Set RS Name before the plugin writes them - in the Blueprint "
                "that creates them; a child actor: from its parent (Get RS Name of the parent plus a suffix)."),
    "placed": ("name the actors of the level in the play world where the reason listed with one says (a child actor "
               "of a placed parent: with Set RS Name before the plugin takes it in - its parent's BeginPlay usually "
               "does, but not once the plugin holds its name; Set RS Name says why when it refuses - or a saved name: "
               "a tag in the parent Blueprint's Child Actor Template, or a name in the child class's defaults), and "
               "one listed with no reason with rs.ActorNames.Tag in the editor, then save the level",
               "Name the actors of the level in the play world where the reason listed with one says (a child actor "
               "of a placed parent: with Set RS Name before the plugin takes it in - its parent's BeginPlay usually "
               "does, but not once the plugin holds its name, which a recording that writes it or a segmentation "
               "sensor that registered it does, and Set RS Name says why when it refuses - or a saved name: a tag in "
               "the parent Blueprint's Child Actor Template, one name per parent class, or a name in the child "
               "class's defaults, one name per child class), and one listed with no reason with rs.ActorNames.Tag in "
               "the editor, then save the level."),
    "shared": ("give each object under a shared name its own RS_Name",
               "Give each object under a shared name its own RS_Name (copies of one Blueprint whose class defaults "
               "carry one RS_Name share it: Set RS Name with make_unique, or a name built from the parent's), or "
               "write them to separate output roots."),
}


def _end_remedies(unnamed, shared, which: int) -> list:
    """Return the remedies for what was found, each once.

    Actors created at runtime, actors of the level, shared names. Both actor remedies when unnamed objects were counted and none is listed.
    """
    kinds = []
    if any(e.get("spawned") is True for e in unnamed):
        kinds.append("spawned")
    if any(e.get("spawned") is not True for e in unnamed):
        kinds.append("placed")
    if shared:
        kinds.append("shared")
    return [_END_REMEDIES[k][which] for k in kinds]


def evaluate_result(result_file: Path | str, editor_returncode: int,
                    frames_rendered: int | None = None) -> tuple[int, str]:
    """Judge a run from its render-result sentinel, and from the editor's exit code only without one.

    The sentinel decides. An editor can exit nonzero after a clean render and shutdown (status 5,
    or -1073741819 after `LogExit: Exiting.`), so a sentinel with a nonzero exit is
    judged on the sentinel and the message states the exit code. No sentinel, or an unreadable
    one => the editor died/hung without finishing => failure, whatever it exited with: the
    editor's own nonzero code (a crash's, the watchdog's 124/125, 130 for Ctrl+C) when it has
    one, else 1.

    frames_rendered is the caller's count from the OUTPUT TREE; a success
    sentinel whose frames_expected differs from it is a failure. The success
    sentinel deliberately carries only frames_expected — sequence.py finishes
    inside the editor and cannot know what landed on disk — so until 2026-08-17
    this read a frames_written key no writer has ever emitted and printed
    "None/318 frames" on every successful render.

    Parameters
    ----------
    result_file : Path | str
        The sentinel sequence.py writes (render_result.json).
    editor_returncode : int
        The editor's exit code, or the watchdog's (launch).
    frames_rendered : int | None
        Image files of this run in the output tree (count_rendered_frames), or None when not
        counted.

    Returns
    -------
    tuple[int, str]
        (exit_code, message): 0 for a success whose frame count agrees or is not known, and for build_only;
        otherwise 1 - or, with no readable sentinel, the editor's nonzero code.
    """
    from pathlib import Path as _P
    p = _P(result_file)
    if not p.exists():
        if editor_returncode != 0:
            return editor_returncode, (f"no result file written and the editor exited nonzero "
                                       f"({editor_returncode}): it did not complete. Expected {p}")
        return 1, ("no result file written — the editor exited without completing "
                   f"(crash/hang?). Expected {p}")
    try:
        r = json.loads(p.read_text())
    except (OSError, json.JSONDecodeError) as e:
        return editor_returncode or 1, f"result file unreadable: {e} (the editor exited {editor_returncode})"
    exit_code, message = _judge_sentinel(r, frames_rendered)
    if editor_returncode != 0:
        message += f"; the editor then exited {editor_returncode} (the result file decides, not the exit status)"
    return exit_code, message


def _judge_sentinel(r: dict, frames_rendered: int | None) -> tuple[int, str]:
    """(exit_code, message) from a parsed render-result sentinel: evaluate_result's verdict."""
    status = r.get("status")
    counted = frames_rendered if frames_rendered is not None else r.get("frames_written")
    shown = counted if counted is not None else "?"
    if status == "success":
        expected = r.get("frames_expected")
        # NOTE: the sentinel is written inside the editor, which cannot see what landed on disk, so a
        # success is held to the caller's count from the output tree whenever both numbers exist. The
        # count is of files written since this run's launch (count_rendered_frames' `since`), so frames an
        # earlier render left in the shared output_dir are not counted. An unknown count (no output tree) is shown as "?", not judged.
        if (counted is not None and isinstance(expected, int) and not isinstance(expected, bool)
                and counted != expected):
            return 1, (f"status=success, but {counted} frame(s) are on disk where the result file expects "
                       f"{expected}: the output tree does not hold this render's frames (frames missing, or "
                       "older frames left in output_dir by another render)")
        message = f"status=success ({shown}/{expected} frames)"
        # sequence_settings.actor_names = "report" (actor_names.py), judged when the render had
        # finished: what the play world's outputs wrote while one usable RS_Name tag did not name
        # the object, and names two live objects were written under in one namespace - each with
        # its remedy. Not judged: its reason. Clean, or no game world ran: nothing more.
        end = r.get("actor_names_end") if isinstance(r.get("actor_names_end"), dict) else {}
        if end.get("outcome") == "problems":
            unnamed, shared = _end_findings(end)
            remedies = _end_remedies(unnamed, shared, 0) or [_END_REMEDIES["spawned"][0], _END_REMEDIES["placed"][0]]
            message += (f"; {end.get('headline') or 'actor names: naming problems were found'}"
                        f"{_listed_names(unnamed)}{_listed_shared(shared, lead='; shared: ')} - "
                        + "; ".join(remedies) + ' (actor_names "refuse" fails a run on this)')
        elif end.get("outcome") == "unavailable":
            reason = end.get("headline") or "actor names: the names this render's outputs wrote were NOT judged"
            message += f"; {reason}"
        return 0, message
    if status == "build_only":
        # sequence.py under `refuse`: rows the check before a render leaves to its end, which a
        # --no-render run never reaches.
        deferred = _as_count(r.get("actor_names_deferred"))
        if deferred:
            return 0, (f"status=build_only - {deferred} actor(s) are named in the play world or not at all: under "
                       '"refuse" a run that renders would render this level and judge them at the end of the render; '
                       "--no-render judged nothing of them")
        return 0, "status=build_only "
    if status == "actor_names_error" and r.get("outcome") == "end_problems":
        # sequence_settings.actor_names = "refuse", judged when the render had FINISHED: what the
        # play world's outputs wrote — actors created at runtime, actors of the level named in the
        # editor world and not in the play world, one name for two live objects. Unlike the refusal
        # below, the level was rendered: a game world played and ended. Each finding that is there
        # is listed and gets its remedy; one that is not, neither.
        unnamed, shared = _end_findings(r.get("actor_names_end"))
        remedies = _end_remedies(unnamed, shared, 1) or [_END_REMEDIES["spawned"][1], _END_REMEDIES["placed"][1]]
        listed = _listed_names(unnamed, lead=" Listed: ", tail=".") + _listed_shared(shared, lead=" Shared: ", tail=".")
        return 1, (f"the level WAS rendered ({shown}/{r.get('frames_expected')} frames are on disk), and the run "
                   f'fails because sequence_settings.actor_names is "refuse" and {r.get("error")}.{listed} '
                   + " ".join(remedies) + ' Then run again; or set actor_names to "report" to accept the render.')
    if status == "actor_names_error" and r.get("outcome") == "end_unavailable":
        # Not a naming problem that was found: it could not be looked for. Naming actors may
        # not help; the reason says what was missing. NOTE: no claim that frames were written -
        # the Movie Render Queue can report a finished render that never ran (sequence.py).
        return 1, (f"the render has ENDED ({shown}/{r.get('frames_expected')} frames counted; what it wrote, if "
                   f'anything, is on disk), and the run fails because sequence_settings.actor_names is "refuse" and '
                   f"{r.get('error')}. The names its outputs wrote could not be judged at all: see the reason "
                   'above. Or set actor_names to "report" to accept the render.')
    if status == "actor_names_error":
        # sequence_settings.actor_names = "refuse" (actor_names.py): the sequence was built,
        # the render was not started.
        actors = r.get("actors") or []
        listed = f" Listed: {', '.join(map(str, actors))}." if actors else ""
        head = ('the level was NOT rendered: sequence_settings.actor_names is "refuse" and '
                f"{r.get('error')}.{listed} ")
        if r.get("outcome") == "problems":
            return 1, (head + "Name the level's actors (rs.ActorNames.Tag in the editor, or "
                       "Content/Python/tag_actor_names.py), save the level and run again; "
                       'or set actor_names to "report" to render anyway.')
        # Not a naming problem: the audit itself could not be made (it was refused, the call
        # failed, or the plugin binary has no such function). Naming actors would not help.
        return 1, (head + "The level's names could not be audited at all: see the reason above "
                   "(the audit was refused, the call failed, or the plugin binary is older "
                   'than the check); or set actor_names to "report" to render anyway.')
    return 1, f"render did not succeed: status={status!r} error={r.get('error')!r}"


# ── Freeze watchdog ──────────────────────────────────────────────────────────
# A render is declared frozen when it stops PRODUCING, not when it runs long.
# The old design was a flat 1-hour ceiling ("a big offline render is minutes, not
# hours"), which series mode falsified: one series is ~110k frames and lands right
# on the hour, so healthy renders were being killed at 95% with no resume.
#
# Two signals, because neither covers the whole run alone (measured on a complete
# run90, 2026-07-31 — 6566 log lines, 22293 files, 497s):
#   - the LOG is busy during boot/shader-compile and again during finalize, but
#     goes quiet mid-render        (max gap alone: 6.3s)
#   - FRAME OUTPUT flows only mid-render, and stops during boot and finalize
#     (max gap alone: 0.7s)
# Their UNION was never silent for more than 3.2s across the entire run, boot and
# shutdown included. 60s therefore carries ~19x margin while catching a hang in a
# minute instead of fifty. Startup gets a much longer window because a cold DDC can
# compile shaders for many minutes; that phase is the one case the 3.2s figure does
# NOT bound, since it was measured with a warm cache.
_POLL_INTERVAL_S        = 5.0
DEFAULT_RENDER_STALL_S  = 60.0
DEFAULT_STARTUP_STALL_S = 20 * 60.0
RC_TIMEOUT = 124        # total wall-clock ceiling hit (opt-in, off by default)
RC_STALL   = 125        # no progress from either signal — editor appears frozen


class _OutputActivity:
    """Newest-mtime probe over the render output tree that never lists frames.

    Creating a file updates its PARENT directory's mtime, so watching the
    DIRECTORIES is enough to observe every frame written. Directory count is fixed
    by the sensor layout (a few dozen) and does not grow with frame count, so a
    poll costs a handful of stat() calls no matter how long the series is.

    Counting the frames themselves is not viable here: walking one SIX-SECOND run's
    output tree took over 120s on this project's DrvFs mount (measured 2026-07-31),
    and a full series is ~100x that. Any progress check built on rglob/_count_files
    would cost more than the thing it is watching.

    Parameters
    ----------
    root : Path
        The output tree's root (sensor_output_dir).
    """

    def __init__(self, root: Path) -> None:
        self._root = root
        self._dirs: list[Path] = []
        self._frozen = False

    def _discover(self) -> None:
        found: list[Path] = []
        stack = [self._root]
        while stack:
            d = stack.pop()
            found.append(d)
            try:
                with os.scandir(d) as it:
                    for e in it:
                        if e.is_dir(follow_symlinks=False):
                            stack.append(Path(e.path))
            except OSError:
                pass            # racing the engine's own mkdir is normal
        self._dirs = found

    def newest(self) -> float | None:
        """Return the newest directory mtime beneath the root, or None while no output tree exists yet.

        The caller reads None as "still starting up". The directory list is rescanned on each
        call until subdirectories exist and their count holds between two calls, then frozen.

        Returns
        -------
        float | None
            The newest st_mtime; None while the root is missing or has no subdirectory.
        """
        if not self._frozen:
            if not self._root.exists():
                return None
            prev = len(self._dirs)
            self._discover()
            # Freeze only once SUBdirectories exist and their count has settled.
            # Freezing on mere root existence would be a silent no-op watchdog:
            # run_batch creates the run directory and writes config/manifest into
            # it BEFORE launching, so the root is already present at t=0. Its own
            # mtime stops moving once the engine starts writing into leaves, so a
            # frozen [root] list would report "no progress" forever.
            if len(self._dirs) > 1 and len(self._dirs) == prev:
                self._frozen = True
        # Root alone is not output. Returning None here keeps the caller in its
        # startup phase (long window) through boot and shader compilation, instead
        # of switching to the short render window before a single frame exists.
        if len(self._dirs) <= 1:
            return None
        newest = None
        for d in self._dirs:
            try:
                m = d.stat().st_mtime
            except OSError:
                continue
            if newest is None or m > newest:
                newest = m
        return newest


def _wait_with_watchdog(proc, logfile, timeout_s: float | None, stall_s: float,
                        startup_stall_s: float, watch_dir: Path | None,
                        progress: "ProgressReporter | None" = None) -> int | None:
    """Block until the editor exits, killing it when it stalls or outlives timeout_s.

    Returns None on a normal exit, or the return code to report if we killed it.
    KeyboardInterrupt propagates to the caller.

    The progress reporter rides this loop rather than running a timer of its own:
    the loop already wakes every 5s and already stats `logfile`, so reading the
    frame counter out of that same file is a second question asked of something
    already in hand — not new polling. It is answered strictly after the kill
    decisions below, so a reporter that somehow throws cannot keep a wedged editor
    alive.
    """
    output      = _OutputActivity(watch_dir) if watch_dir else None
    started     = time.monotonic()
    last_change = started
    newest_seen: float | None = None
    saw_output  = False

    while True:
        try:
            proc.wait(timeout=_POLL_INTERVAL_S)
            if progress:
                progress.poll(time.monotonic())
                progress.finish(time.monotonic())
            return None                                  # exited on its own
        except subprocess.TimeoutExpired:
            pass

        now = time.monotonic()
        if timeout_s is not None and now - started >= timeout_s:
            proc.kill()
            proc.wait()
            print(f"*** Editor exceeded the {timeout_s:.0f}s ceiling — killed. See {logfile}")
            return RC_TIMEOUT

        marks: list[float] = []
        try:
            marks.append(os.stat(logfile).st_mtime)
        except OSError:
            pass
        if output is not None:
            m = output.newest()
            if m is not None:
                marks.append(m)
                saw_output = True

        if marks:
            newest = max(marks)
            if newest_seen is None or newest > newest_seen:
                newest_seen, last_change = newest, now

        # Before the first frame we are still in boot/shader-compile; after it, a
        # 60s silence means something is genuinely wedged. With no watch_dir (an
        # MRQ-only config) saw_output never flips and the generous startup window
        # applies throughout — log activity alone still catches a hard freeze.
        window = stall_s if saw_output else startup_stall_s
        idle   = now - last_change
        if idle > window:
            phase = "rendering" if saw_output else "startup"
            proc.kill()
            proc.wait()
            if progress:
                progress.finish(now)
            print(f"*** No log or frame output for {idle:.0f}s during {phase} "
                  f"(limit {window:.0f}s) — editor appears frozen; killed. See {logfile}")
            return RC_STALL

        if progress:
            progress.poll(now)


# ── Progress and timing ──────────────────────────────────────────────────────
# Progress is read from the LOG, never by counting output files. Every UE log line
# carries the engine frame counter in its prefix — "[2026.08.03-12.07.31:389][389]
# LogRealisticSensors: ..." — and that counter tracks rendered frames closely
# enough to drive a percentage (554 at completion against 546 expected; run90,
# 2026-08-03). Reading it means seeking to the END of the log for a few KB. That
# costs 3.5 ms on this DrvFs mount — the file OPEN dominates, not the read — and,
# critically, does NOT grow with the run: the same 3.5 ms at frame 100,000 as at
# frame 100, against a 5 s poll interval.
#
# Every file-counting alternative scales with frames written. Measured on one
# 5978-file tree on this project's DrvFs mount (W012, 2026-08-03):
#     rglob + is_file()   25.43 s      <- the cost is the per-entry stat syscall
#     rglob, no stat       0.24 s
#     os.scandir           0.052 s     <- 450x cheaper, but still O(files)
#     log tail             0.0035 s    <- O(1), and that is the whole point
# W011 concluded from the rglob figure that no live progress check was affordable.
# That generalized one implementation's cost to every implementation; the log tail
# was available the whole time.
_FRAME_RE   = re.compile(rb"^\[[^\]]*\]\[\s*(\d+)\]", re.M)
_TAIL_BYTES = 8192


def read_log_frame(logfile: Path | str) -> int | None:
    """Newest engine frame number in the log, or None if none has appeared yet.

    Anchored to the line prefix (^[timestamp][frame]) rather than any bracket pair,
    because log BODIES contain brackets too ("Finished processing Camera Cut [1/1]",
    "Set CVar [[r.ViewDistanceScale:1.0]]"). A tail read can begin mid-line; the ^
    anchor simply declines to match the partial one.

    Parameters
    ----------
    logfile : Path | str
        The editor's log; only its last 8 KB are read.

    Returns
    -------
    int | None
        The last line prefix's frame field - GFrameCounter % 1000 (unwrap_frame) - or None when
        no line has one or the log cannot be read.
    """
    try:
        with open(logfile, "rb") as f:
            f.seek(0, os.SEEK_END)
            size = f.tell()
            f.seek(max(0, size - _TAIL_BYTES))
            tail = f.read()
    except OSError:
        return None
    last = None
    for last in _FRAME_RE.finditer(tail):
        pass
    return int(last.group(1)) if last else None


# The value read above is NOT the engine frame number — it is that number MODULO
# 1000. UE formats the prefix as `Appendf(TEXT("[%3llu]"), GFrameCounter % 1000)`
# (Engine/Source/Runtime/Core/Private/Misc/OutputDeviceHelper.cpp:24,30,35,39), so
# it wraps every 1000 ticks and no 4-digit prefix can ever appear.
#
# INCIDENT (2026-08-03): a 2352-frame series render froze the progress line at 990
# and recorded frames_seen=360. The reader treated the wrapped value as monotonic
# and DISCARDED every decrease, so it latched at the first cycle's high-water mark.
# The design was validated only on run90 — 546 frames, entirely inside the first
# cycle — which is why a wrap was never observed. Series mode always exceeds 1000
# (a full series is ~110k frames, i.e. 110 wraps).
#
# NEGATION: never compare two readings of this counter directly, and never filter
# on "it went backwards" — a decrease is the wrap, not a bad sample.
def unwrap_frame(prev: int | None, raw: int) -> int:
    """Reconstruct the true GFrameCounter from its %1000 log representation.

    `prev` is the previous UNWRAPPED value, so `prev % 1000` is the previous raw
    reading and `(raw - prev) % 1000` is the distance travelled since. The counter
    only ever advances, so that forward distance is unambiguous — provided fewer
    than 1000 ticks passed between the two readings. Measured margin: the poller
    samples every 5s at ~4.7 ticks/s (~23 ticks), and replaying the real series0
    log stays exact at poll intervals up to 120s, breaking only at 300s.

    Deliberately does NOT take the expected frame count. Clamping to it would hide
    a render that OVERRUNS its expected length, which is the one thing the deferred
    frame-count bound guard needs this counter to reveal.

    Parameters
    ----------
    prev : int | None
        The previous unwrapped value, or None for the first reading.
    raw : int
        The new reading, 0-999.

    Returns
    -------
    int
        The unwrapped counter: `raw` for the first reading.
    """
    return raw if prev is None else prev + (raw - prev) % 1000


def expected_frames(config_path: Path) -> int | None:
    """Frames this config will produce, known BEFORE anything renders.

    THE SAME FORMULA THE EDITOR USES — DilationMap.expected_frames, the figure
    sequence.py writes as frames_expected in render_result.json. Until
    2026-08-26 this was round(length_seconds * fps), "verified exact on run90"
    (18.186530 * 30 -> 546): a case where the two formulas happen to agree.
    They disagreed by one whenever the fractional part of length * fps was below
    0.5 — the editor then counted floor(n) + 1 (dilation_map.py), and round(n)
    was read as under-counting it. On a 2315.31 s series that
    is render_result.json 69460 against timing.json 69459: two files in one
    directory disagreeing about one number, which rsforge reported from
    the outside (a consumer project's verification report of a compute-cluster
    run, 2026-08-26, §3.5). It also follows the time-dilation curve, which the
    plain product ignored. NOTE: since 2026-11-04 both files count to the sequence's
    rounded playback end (dilation_map.playback_end_frame), so an undilated render
    expects round(length * fps) again; the floor(n) + 1 of 2026-08-26 counted one
    frame more than MRQ wrote whenever that fraction was below 0.5.

    Having it up front is what makes a percentage and an ETA possible at all;
    without a denominator there is only a frame number.

    Parameters
    ----------
    config_path : Path
        The config file.

    Returns
    -------
    int | None
        The frame count, a missing length_seconds or fps taking the editor's default
        (DEFAULT_LENGTH_SECONDS, DEFAULT_FPS); None when the config cannot be read or has no
        sequence_settings object, or a length_seconds or fps that float() refuses;
        the playback end (playback_end_frame) when the dilation curve is one DilationMap refuses
        with a ValueError.
    """
    try:
        data = json.loads(config_path.read_text(encoding="utf-8"))
        ss = data["sequence_settings"]
        length = float(ss.get("length_seconds", DEFAULT_LENGTH_SECONDS))
        fps = float(ss.get("fps", DEFAULT_FPS))
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return None
    try:
        return DilationMap.from_config(data.get("time_dilation"), length).expected_frames(fps)
    except ValueError:
        # A dilation config the editor will refuse too (sequence.py builds the
        # same map). The plain product is the only denominator left, and the
        # render is about to fail on the same input anyway.
        return playback_end_frame(fps, length)


def _fmt_hms(seconds: float | None) -> str:
    if seconds is None or seconds < 0 or seconds != seconds:      # NaN-safe
        return "--:--"
    s = int(seconds)
    return f"{s // 3600}:{(s % 3600) // 60:02d}:{s % 60:02d}" if s >= 3600 \
        else f"{s // 60}:{s % 60:02d}"


class ProgressReporter:
    """Prints render progress from the log's frame counter.

    TTY-aware on purpose. An overwriting line is right when someone is watching,
    and is exactly wrong when output is redirected or run under nohup — the server
    lane — where carriage returns collapse the whole run into one unreadable line.
    Redirected output therefore gets timestamped lines on a slower cadence instead.

    Parameters
    ----------
    logfile : Path | str
        The editor's log (read_log_frame).
    total : int | None
        The expected frame count (expected_frames); None or 0 shows no percentage or ETA.
    label : str
        Leads each line (main passes the config's stem).
    stream : object | None
        Where lines go: anything with write, flush and isatty; None is sys.stdout.
    isatty : bool | None
        Overwrite one line (True) or print timestamped lines (False); None asks the stream.
    line_interval_s : float
        Seconds between timestamped lines when not a TTY.
    """

    def __init__(self, logfile: Path | str, total: int | None, label: str = "",
                 stream: object | None = None, isatty: bool | None = None,
                 line_interval_s: float = 30.0) -> None:
        self.logfile   = logfile
        self.total     = total or None            # 0 is not a usable denominator
        self.label     = label
        self.stream    = stream if stream is not None else sys.stdout
        self.tty       = self.stream.isatty() if isatty is None else isatty
        self.interval  = line_interval_s
        self.frame: int | None = None
        self._first: tuple[float, int] | None = None   # (t, frame) of first sighting
        # None, not 0.0: "have not printed yet" must not depend on how large the
        # monotonic clock happens to be. With 0.0 the first line printed only
        # because real clocks are big, and vanished under any clock starting near
        # zero — including every test.
        self._last_line: float | None = None
        self._dirty     = False

    def rate(self, now: float) -> float | None:
        """Return frames per second since the FIRST frame was seen.

        Deliberately not since launch, so engine boot and shader compilation do not drag the live
        rate down and inflate the ETA at the exact moment it matters most.

        Parameters
        ----------
        now : float
            time.monotonic() now.

        Returns
        -------
        float | None
            The rate; None before a frame was seen, or before time or frames have advanced.
        """
        if self._first is None or self.frame is None:
            return None
        t0, f0 = self._first
        dt, df = now - t0, self.frame - f0
        return df / dt if dt > 0 and df > 0 else None

    def eta_s(self, now: float) -> float | None:
        """Return the seconds left at the current rate.

        Parameters
        ----------
        now : float
            time.monotonic() now.

        Returns
        -------
        float | None
            Never negative; None without a rate, a total or a frame.
        """
        r = self.rate(now)
        if r is None or self.total is None or self.frame is None:
            return None
        return max(0.0, (self.total - self.frame) / r)

    def poll(self, now: float) -> None:
        """Read the log and print if due. Safe to call every watchdog tick.

        On a TTY the line is rewritten when the frame changed; otherwise a timestamped line is
        printed at most every line_interval_s.

        Parameters
        ----------
        now : float
            time.monotonic() now.
        """
        raw = read_log_frame(self.logfile)
        if raw is not None:
            # unwrap_frame, never a `raw > self.frame` test: the log counter is
            # GFrameCounter % 1000, so past tick 1000 a DECREASE is the ordinary
            # case. The old comparison read it as a stale sample and discarded it,
            # freezing this line at 990 for the rest of a 2352-frame render.
            f = unwrap_frame(self.frame, raw)
            if f != self.frame:
                self.frame, self._dirty = f, True
            if self._first is None and f > 0:
                self._first = (now, f)
        if self.tty:
            if self._dirty:
                self._write(f"\r{self.line(now)}\033[K")
                self._dirty = False
        elif self._last_line is None or now - self._last_line >= self.interval:
            self._write(time.strftime("[%H:%M:%S] ") + self.line(now) + "\n")
            self._last_line = now

    def line(self, now: float) -> str:
        """Return the progress line: frame, percent, rate, elapsed time and time left.

        Parameters
        ----------
        now : float
            time.monotonic() now.

        Returns
        -------
        str
            "<label>  starting..." until a nonzero frame is seen; the frame and percentage are
            clamped to the total for display.
        """
        # The counter sits at 0 through boot and shader compilation. Reporting "0%"
        # there would claim the render had started and stalled; it has not started.
        if not self.frame:
            return f"{self.label}  starting..."
        pct  = f"  {min(100, 100 * self.frame // self.total):3d}%" if self.total else ""
        of   = f"/{self.total}" if self.total else ""
        r    = self.rate(now)
        rate = f"  {r:.1f} f/s" if r else ""
        eta  = self.eta_s(now)
        # The counter can overshoot the expected frame count near the end (554 vs
        # 546 on run90) because it counts engine ticks, not written frames. Both
        # the numerator and the percentage are clamped for DISPLAY, because
        # "frame 554/546  100%" reads as a bug; the raw value is preserved in
        # timing.json as engine_ticks_seen, where the overshoot is diagnostic.
        shown = min(self.frame, self.total) if self.total else self.frame
        return (f"{self.label}  frame {shown}{of}{pct}{rate}"
                f"  {_fmt_hms(now - (self._first[0] if self._first else now))} elapsed"
                + (f"  {_fmt_hms(eta)} left" if eta is not None else ""))

    def finish(self, now: float) -> None:
        """Close out the line so following output does not land on top of it.

        Only on a TTY, once a frame has been seen.

        Parameters
        ----------
        now : float
            time.monotonic() now.
        """
        if self.tty and self.frame:
            self._write(f"\r{self.line(now)}\033[K\n")

    def _write(self, s: str) -> None:
        try:
            self.stream.write(s)
            self.stream.flush()
        except (OSError, ValueError):
            pass          # a closed or broken stream must never kill a render


# ── Log facts (parsed once, after the run) ───────────────────────────────────
# All of these come from lines UE already writes, so they cost one pass over a
# file that is already on disk. Patterns verified against a real run90 log
# (2026-08-03); anything that fails to match yields None rather than a guess.
_LOG_TS_RE     = re.compile(r"^\[(\d{4}\.\d{2}\.\d{2}-\d{2}\.\d{2}\.\d{2}):(\d{3})\]")
_MRQ_DONE_RE   = re.compile(r"Movie Pipeline completed\. Duration: \+(\d+):(\d+):(\d+)\.(\d+)")
_MRQ_START_RE  = re.compile(r"MoviePipelineLinearExecutorBase starting \d+ jobs")
_GPU_RE        = re.compile(r"LogRHI:\s+Name:\s*(.+?)\s*$")
_DRIVER_RE     = re.compile(r"Driver Version:\s*([^\s(]+)")
_CORES_RE      = re.compile(r"CPU Page size=\d+, Cores=(\d+)")
_RAM_RE        = re.compile(r"Physical Memory:.*?([\d.]+) MB total")
_RHI_RE        = re.compile(r"Using Default RHI:\s*(\S+)")


def _log_ts(line: str) -> float | None:
    """Seconds-since-epoch-ish float from a log line prefix, or None.

    Only ever used for DIFFERENCES between two lines in the same log, so the
    absolute epoch does not matter — which is why no timezone handling appears
    here. Note the very first log line has no timestamp at all ("LogWindows:
    Failed to load 'aqProf.dll'"), one reason total wall time is measured by our
    own clock rather than derived from the log.
    """
    m = _LOG_TS_RE.match(line)
    if not m:
        return None
    try:
        t = time.mktime(time.strptime(m.group(1), "%Y.%m.%d-%H.%M.%S"))
    except ValueError:
        return None
    return t + int(m.group(2)) / 1000.0


def parse_log_facts(logfile: Path | str) -> dict:
    """One pass over the log for phase boundaries and host identity.

    The host block is what makes two runs on different machines comparable — the
    open question is why a 3090 server fails where a 4090 desktop
    succeeds, and a timing record that does not say which GPU produced it cannot
    help answer that.

    Parameters
    ----------
    logfile : Path | str
        The editor's log.

    Returns
    -------
    dict
        render_s (MRQ's own duration), shader_compile_s (the span of shader-compiler lines before
        the render), mrq_start_ts, and host (gpu, driver, cores, ram_mb, rhi, as found). What
        is not found - or not reached, when the log cannot be read - stays None (absent in host).
    """
    facts: dict = {"render_s": None, "shader_compile_s": None, "mrq_start_ts": None,
                   "host": {}}
    shader_first = shader_last = None
    mrq_start = None
    try:
        with open(logfile, "r", errors="replace") as f:
            for line in f:
                if mrq_start is None and _MRQ_START_RE.search(line):
                    mrq_start = _log_ts(line)
                elif "LogShaderCompilers" in line and mrq_start is None:
                    ts = _log_ts(line)
                    if ts is not None:
                        shader_first = ts if shader_first is None else shader_first
                        shader_last  = ts
                if (m := _MRQ_DONE_RE.search(line)):
                    h, mi, s, ms = (int(g) for g in m.groups())
                    facts["render_s"] = h * 3600 + mi * 60 + s + ms / 1000.0
                host = facts["host"]
                if "gpu" not in host and (m := _GPU_RE.search(line)):
                    host["gpu"] = m.group(1)
                if "driver" not in host and (m := _DRIVER_RE.search(line)):
                    host["driver"] = m.group(1)
                if "cores" not in host and (m := _CORES_RE.search(line)):
                    host["cores"] = int(m.group(1))
                if "ram_mb" not in host and (m := _RAM_RE.search(line)):
                    host["ram_mb"] = round(float(m.group(1)))
                if "rhi" not in host and (m := _RHI_RE.search(line)):
                    host["rhi"] = m.group(1)
    except OSError:
        return facts
    facts["mrq_start_ts"] = mrq_start
    # A SPAN, not compile CPU time: first to last shader-compiler line before the
    # render begins. On a warm cache this is a few seconds of setup chatter (4.6 s
    # on run90); on a cold cache it is the minutes that otherwise make two
    # identical configs look inexplicably different. Reported as the approximation
    # it is, because the exact "compiled N shaders in X s" line format has not been
    # seen on a cold-cache 5.7 log here and will not be guessed at.
    if shader_first is not None and shader_last is not None:
        facts["shader_compile_s"] = round(shader_last - shader_first, 2)
    return facts


def write_timing(path: Path, *, run_id: str, started_wall: float, total_s: float,
                 frames_expected: int | None, engine_ticks_seen: int | None,
                 frames_rendered: int | None = None,
                 exit_code: int, editor_exit_code: int | None, ue_path: str | None = None,
                 logfile: Path | str) -> dict:
    """Write timing.json next to render_result.json: the run directory's record of its own cost.

    Two exit codes, because they answer different questions. `exit_code` is the code
    run_workflow EXITS with — the run's verdict, what a batch or a shell reads.
    `editor_exit_code` is the editor process's (or the watchdog's RC_TIMEOUT / RC_STALL,
    130 for Ctrl+C), or null when launch() never returned one. They differ whenever run_workflow fails a
    run whose editor exited 0: no result file, a failed render, actor_names_error after a
    full render. Until 2026-10-13 the file carried only the editor's, under `exit_code`,
    so such a run read as a success here. They differ the other way when the result file
    says success and the editor then exited nonzero (evaluate_result: the result file decides).

    Two average rates, because they answer different questions and differ by 30%
    on a short run (run90: 5.02 vs 3.87 f/s). fps_render is how hard the SCENE is;
    fps_job is how long a SWEEP of these will actually take, boot included. For a
    batch of short runs the engine startup dominates and only fps_job predicts
    anything; on a long series the two converge.

    Clock note: total_s is OUR wall clock (process spawn to exit) while render_s
    and startup_s come from the log's own timestamps. finalize_s is the remainder,
    so it also absorbs the unmeasured sliver before UE's timestamped logger exists
    — the log's first line ("Failed to load 'aqProf.dll'") has no timestamp at all.
    That is why finalize_s is reported as a remainder and not as a measurement.

    Parameters
    ----------
    path : Path
        Where to write it.
    run_id : str
        The run's name (main passes the config's stem).
    started_wall : float
        time.time() at the start, for "started".
    total_s : float
        Monotonic seconds from before the launch to now.
    frames_expected : int | None
        expected_frames' count.
    engine_ticks_seen : int | None
        read_log_ticks' count.
    frames_rendered : int | None
        count_rendered_frames' count.
    exit_code : int
        The code run_workflow exits with.
    editor_exit_code : int | None
        The editor's (or the watchdog's) code, or None.
    ue_path : str | None
        The engine that ran.
    logfile : Path | str
        The editor's log (parse_log_facts).

    Returns
    -------
    dict
        The record; a write that fails (OSError) is passed over, and the record still returned.
    """
    facts     = parse_log_facts(logfile)
    render_s  = facts["render_s"]
    log_start = _log_start_ts(logfile)
    startup_s = (facts["mrq_start_ts"] - log_start) \
        if facts["mrq_start_ts"] is not None and log_start is not None else None
    finalize_s = (round(total_s - (startup_s or 0) - render_s, 2)
                  if render_s is not None and startup_s is not None else None)
    # Rate numerator, best source first. frames_rendered is what actually landed on
    # disk, so it is right on a SUCCESS and still right on a run killed half way —
    # which is the run whose rate you most want. Only when it is unavailable does
    # this fall back to the expected count (success) or the tick count (failure).
    # Before 2026-08-03 the failure branch used the RAW log counter, which is
    # GFrameCounter % 1000: a stalled 2352-frame render reported its throughput
    # from 360, understating it ~6.5x at exactly the moment the number mattered.
    # NOTE: "did the editor exit cleanly" is the EDITOR's code, not the run's verdict: a render
    # that completed and that run_workflow then fails (actor_names_error) did render its frames.
    frames = frames_rendered or (frames_expected if editor_exit_code == 0 else engine_ticks_seen)
    data = {
        "run_id":           run_id,
        "started":          time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(started_wall)),
        "ended":            time.strftime("%Y-%m-%dT%H:%M:%S"),
        "total_s":          round(total_s, 2),
        "render_s":         round(render_s, 2) if render_s is not None else None,
        "startup_s":        round(startup_s, 2) if startup_s is not None else None,
        "shader_compile_s": facts["shader_compile_s"],
        "finalize_s":       finalize_s if finalize_s is None or finalize_s >= 0 else None,
        "frames_expected":  frames_expected,
        "frames_rendered":  frames_rendered,
        # Engine TICKS, not frames — GFrameCounter, unwrapped past its %1000 log
        # representation. Runs ~8 above frames_rendered (setup ticks before the
        # first frame). Named for what it is: the previous name, frames_seen,
        # invited exactly the comparison that hid the 2026-08-03 wrap bug.
        "engine_ticks_seen": engine_ticks_seen,
        "fps_render":       round(frames / render_s, 2) if frames and render_s else None,
        "fps_job":          round(frames / total_s, 2) if frames and total_s > 0 else None,
        "exit_code":        exit_code,
        "editor_exit_code": editor_exit_code,
        # The engine that ACTUALLY ran. Anything reading the environment is only
        # a hint: on 2026-08-17 the UE_ROOT env var said the 5.7 source build
        # while the run used Epic 5.8. This field is the per-run truth.
        "ue_path":          ue_path,
        "host":             facts["host"],
    }
    try:
        path.write_text(json.dumps(data, indent=2))
    except OSError:
        pass              # a render that worked must not fail over its own bookkeeping
    return data


def exit_code_of(error: BaseException) -> int:
    """Return the code this process exits with when launch() raised `error` (main).

    130 for an interrupt (main exits with it itself: an uncaught KeyboardInterrupt would end the process with the
    platform's own code, which this could not know); for a SystemExit what Python exits with —
    0 for None, its integer (a bool is one) as it is, 1 for anything else (a message); else 1,
    what Python exits with for an uncaught exception.

    Parameters
    ----------
    error : BaseException
        What launch() raised.

    Returns
    -------
    int
        The exit code.
    """
    if isinstance(error, KeyboardInterrupt):
        return 130
    if isinstance(error, SystemExit):
        if error.code is None:
            return 0
        return int(error.code) if isinstance(error.code, int) else 1
    return 1


def end_after_launch_error(error: BaseException, exit_code: int) -> None:
    """End main when launch() raised `error`, with the exit_code timing.json recorded (exit_code_of).

    An interrupt exits with it here (sys.exit) — re-raised, the exit code would be the
    platform's — and anything else is re-raised, which Python exits with as exit_code_of says.

    Parameters
    ----------
    error : BaseException
        What launch() raised.
    exit_code : int
        exit_code_of(error), as recorded.

    Raises
    ------
    error
        The `error` given, re-raised, when it is not a KeyboardInterrupt.
    """
    if isinstance(error, KeyboardInterrupt):
        print("\n*** Interrupted (Ctrl+C) before the editor's wait")
        sys.exit(exit_code)
    raise error


def finish_run(result_file: Path | str, editor_rc: int | None, frames_rendered: int | None, *,
               launch_error: BaseException | None, timing_path: Path, **timing: object) -> tuple[int, str]:
    """Judge the run and record it in timing.json, the run's exit code beside the editor's.

    (exit_code, message) from evaluate_result, then timing.json
    with that exit_code beside the editor's. main calls it from its `finally`, so it must not
    raise and must write the timing file whatever happened. The recorded `exit_code` is the code
    this process exits with:
      - the editor ran: evaluate_result's — 0, 1, or the editor's own nonzero code (the watchdog's
        RC_TIMEOUT 124 / RC_STALL 125, 130 for a Ctrl+C launch() caught, a crash's code);
      - launch_error: launch() raised (the editor did not start, an interrupt outside its wait).
        There is no editor code: editor_rc is None, written as `editor_exit_code: null` (no number,
        so no sentinel a real returncode — a POSIX signal kill is negative — could collide with),
        and exit_code_of(launch_error) is what main then exits with (end_after_launch_error);
      - evaluate_result raising is a failed run (1) with the reason as its message, never a
        missing timing file.
    NOTE: run_workflow is a Windows tool, where an editor's returncode is its exit code. On POSIX
    an editor killed by a signal has a negative returncode (-9): recorded as it is in both fields,
    while sys.exit(-9) ends this process with 247.

    Parameters
    ----------
    result_file : Path | str
        The render-result sentinel.
    editor_rc : int | None
        launch()'s code, or None when it never returned one.
    frames_rendered : int | None
        count_rendered_frames' count, or None.
    launch_error : BaseException | None
        What launch() raised, or None.
    timing_path : Path
        Where timing.json goes.
    **timing : object
        write_timing's other keyword arguments.

    Returns
    -------
    tuple[int, str]
        (exit_code, message).
    """
    if launch_error is not None:
        exit_code = exit_code_of(launch_error)
        message = f"the editor was not run to completion: run_workflow ended by {launch_error!r}"
    else:
        try:
            exit_code, message = evaluate_result(result_file, editor_rc, frames_rendered)
        except Exception as e:      # the verdict is "failed"; the timing file is still written
            exit_code, message = 1, f"the run's result could not be evaluated: {e!r}"
    write_timing(timing_path, frames_rendered=frames_rendered, exit_code=exit_code,
                 editor_exit_code=editor_rc, **timing)
    return exit_code, message


def _log_start_ts(logfile) -> float | None:
    """Timestamp of the first log line that has one.

    Not the first line: UE writes several hundred lines before its timestamped
    logger exists (run90's log carries 398 of them — DLL load failures, plugin
    mounts, config reads). A 200-line cap silently returned None here and left
    startup_s unmeasurable; the bound is generous now and exists only so a
    pathological log cannot make this scan the whole file.
    """
    try:
        with open(logfile, "r", errors="replace") as f:
            for _ in range(5000):
                line = f.readline()
                if not line:
                    break
                if (ts := _log_ts(line)) is not None:
                    return ts
    except OSError:
        pass
    return None


def sensor_output_dir(config_path: Path, project_dir: Path) -> Path | None:
    """Where this config's render will write, derived from the config alone.

    sitewatch bakes the run id into BP_SensorWorldSubsystem.OutputPath (e.g.
    "RealisticSensors/run90"); the plugin resolves a relative OutputPath against
    ProjectSavedDir. We watch that root rather than its SensorSystem/ subtree so
    MRQ's own Render/ output counts as progress too. Returns None when the config
    drives no sensor subsystem, leaving the watchdog on log activity alone.

    Parameters
    ----------
    config_path : Path
        The config file.
    project_dir : Path
        The project's folder.

    Returns
    -------
    Path | None
        The BP_SensorWorldSubsystem actor entry's `variables.OutputPath` (a relative one under
        <project>/Saved); None without that entry or its OutputPath, or when the config cannot be
        read.
    """
    try:
        data = json.loads(config_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    for actor in data.get("actors", []):
        if actor.get("name") == "BP_SensorWorldSubsystem":
            out = (actor.get("variables") or {}).get("OutputPath")
            if not out:
                return None
            p = Path(out)
            return p if p.is_absolute() else project_dir / "Saved" / p
    return None


_IMAGE_SUFFIXES = (".png", ".exr", ".jpg", ".jpeg", ".bmp")


def render_output_dir(config_path: Path, project_dir: Path) -> Path | None:
    """Local path of `sequence_settings.output_dir`: the folder the editor writes the frames to.

    The forms are the editor's (sequence.resolve_output_path), read the same way: unset or "" is
    <project>/Saved/RealisticSensors/Render; "/Game/PATH" is under the project's Content folder,
    so a leading "/Game/../" is the project root; an absolute path is itself; anything else is
    relative to the config file's folder. Like the editor, the "/Game/" test is on the string as
    written: a backslash spelling of it is not that form.

    Parameters
    ----------
    config_path : Path
        The config file.
    project_dir : Path
        The project's folder.

    Returns
    -------
    Path | None
        The local path; None when the config cannot be read.
    """
    try:
        data = json.loads(config_path.read_text(encoding="utf-8"))
        out  = data.get("sequence_settings", {}).get("output_dir")
    except (OSError, ValueError, AttributeError):
        return None
    if not out:
        return project_dir / "Saved" / "RealisticSensors" / "Render"
    out = str(out)
    for prefix, base in (("/Game/../", project_dir), ("/Game/", project_dir / "Content")):
        if out.startswith(prefix):
            return base / out[len(prefix):]
    p = Path(out)
    return p if p.is_absolute() else (config_path.parent / p).resolve()


_LAUNCH_STAMP = "launch.stamp"


def _under_wsl() -> bool:
    """Tell whether this Python runs under WSL (a Linux kernel that Microsoft built)."""
    if os.environ.get("WSL_DISTRO_NAME"):
        return True
    try:
        return "microsoft" in Path("/proc/sys/kernel/osrelease").read_text().lower()
    except OSError:
        return False


def _on_windows_drive_from_wsl(folder: Path) -> bool:
    """Tell whether a folder is on a Windows drive (D:, C:, ...) seen from WSL: its files carry the Windows clock.

    False on native Windows, on native Linux, and for a WSL-native folder (`wslpath -w` gives a
    UNC path for those, not a drive letter).

    Raises
    ------
    RuntimeError
        Under WSL, for a /mnt/<drive> folder while wslpath or cmd.exe cannot be found: the stamp
        could then only be written from WSL, on the wrong clock.
    """
    if not IS_LINUX or not _under_wsl():
        return False
    if shutil.which("wslpath") is None or shutil.which("cmd.exe") is None:
        if re.match(r"^/mnt/[A-Za-z](/|$)", str(folder.absolute())):
            raise RuntimeError(f"{folder} is on a Windows drive, but wslpath or cmd.exe is not on PATH: the launch "
                               "stamp must be created by a Windows process (WSL interop), and cannot be")
        return False
    r = subprocess.run(["wslpath", "-w", str(folder)], capture_output=True, text=True)
    return r.returncode == 0 and re.match(r"^[A-Za-z]:\\", r.stdout.strip()) is not None


def write_launch_stamp(log_dir: Path, render_dir: Path | None) -> float:
    """Write `launch.stamp` next to workflow.log and return its mtime: the cutoff for this run's frames.

    NOTE: the cutoff is a FILE time, never time.time(). Under WSL, time.time() is WSL's clock and
    the frames' times are the Windows clock, and the two can differ (testbed 2.1b C2). From WSL
    onto a Windows drive the stamp is created by a WINDOWS process (cmd.exe), never by Python:
    the engine is a Windows process too, so cmd.exe and the engine both stamp their files from
    the Windows clock, which is why the stamp's mtime and a frame's compare without slack. On
    native Linux and native Windows the plain Python write already uses the frames' clock.

    From the callees: _on_windows_drive_from_wsl raises RuntimeError when the stamp needs cmd.exe
    and it cannot be found, and cmd.exe failing to create the stamp raises
    subprocess.CalledProcessError (subprocess.run's check). Nothing falls back to a WSL write:
    that would bring back the clock mix this function exists to remove.

    Parameters
    ----------
    log_dir : Path
        The folder that holds workflow.log. It exists before launch (resolve_logfile).
    render_dir : Path | None
        Where the frames will land (render_output_dir); it may not exist yet.

    Returns
    -------
    float
        The stamp's st_mtime, for count_rendered_frames' `since`.

    Raises
    ------
    RuntimeError
        Under WSL, when the log folder and the frames' nearest existing folder are on different
        sides (one on a Windows drive, one WSL-native): their files would carry different clocks.
    """
    on_drive = _on_windows_drive_from_wsl(log_dir)
    if render_dir is not None:
        anchor = render_dir
        while not anchor.exists() and anchor.parent != anchor:
            anchor = anchor.parent
        if _on_windows_drive_from_wsl(anchor) != on_drive:
            raise RuntimeError(f"the log folder {log_dir} and the frames' folder {render_dir} (nearest existing: "
                               f"{anchor}) are on different sides of WSL, so their file times come from different "
                               "clocks: put the log and the frames on the same side (log_dir / output_dir)")
    stamp = log_dir / _LAUNCH_STAMP
    if on_drive:
        stamp.unlink(missing_ok=True)       # a fresh file, so its time is cmd.exe's, not a truncation's
        # Run IN the stamp's folder with a bare name: no path quoting through cmd.exe, and no UNC-cwd warning.
        # /d: skip the user's cmd AutoRun.
        subprocess.run(["cmd.exe", "/d", "/c", f"type nul > {_LAUNCH_STAMP}"], cwd=log_dir,
                       capture_output=True, check=True)
    else:
        stamp.write_text(f"{time.time()}\n", encoding="utf-8")   # the content is for a reader; the mtime decides
    return stamp.stat().st_mtime


def count_rendered_frames(render_dir: Path | None, since: float | None = None) -> int | None:
    """Image files actually written, or None if the directory never appeared.

    `since` (a file mtime from write_launch_stamp, so from the frames' own clock) counts only
    files modified at or after it: the output folder is shared and never cleared, so an
    earlier, longer render's frames would otherwise count towards this run (testbed 2.1a
    review, 2026-10-22). That costs one stat per IMAGE entry, at completion only.

    The ONE honest answer to "how many frames came out", and the only one that
    survives a killed run. The log counter cannot answer it: it counts engine
    ticks, which overshoot by a stable +8 (554/546 on run90, 2360/2352 on series0).

    scandir, never rglob — W012 measured 25.43s vs 0.052s over one 5978-file tree
    on this DrvFs mount, because rglob's is_file() is a fresh stat syscall per
    entry while scandir gets the type free with the directory read. Called ONCE at
    completion, not per poll: the O(1) log tail exists to keep the polling loop
    cheap, and a single end-of-run walk does not touch that.

    Parameters
    ----------
    render_dir : Path | None
        The frames' folder (render_output_dir), walked whole; None counts nothing.
    since : float | None
        Count only files whose mtime is at or after it; None counts all.

    Returns
    -------
    int | None
        Files ending in .png, .exr, .jpg, .jpeg or .bmp (any case); None when render_dir is None
        or does not exist.
    """
    if render_dir is None or not render_dir.exists():
        return None
    total, stack = 0, [render_dir]
    while stack:
        try:
            with os.scandir(stack.pop()) as it:
                for e in it:
                    if e.is_dir(follow_symlinks=False):
                        stack.append(Path(e.path))
                    elif e.name.lower().endswith(_IMAGE_SUFFIXES):
                        if since is None or e.stat().st_mtime >= since:
                            total += 1
        except OSError:
            continue          # a directory that vanished mid-walk is not an error
    return total


def read_log_ticks(logfile: Path | str) -> int | None:
    """Total engine ticks in a log, unwrapped across every %1000 rollover.

    Whole-file scan, unlike read_log_frame's O(1) tail — correct only because this
    runs ONCE, after the editor exits. The live poller cannot use it and does not
    need to: it holds its own running value across polls.

    Parameters
    ----------
    logfile : Path | str
        The editor's log.

    Returns
    -------
    int | None
        The last line's frame field, unwrapped; None when no line has one or the log cannot be
        read.
    """
    try:
        with open(logfile, "rb") as f:
            data = f.read()
    except OSError:
        return None
    frame = None
    for m in _FRAME_RE.finditer(data):
        frame = unwrap_frame(frame, int(m.group(1)))
    return frame


# ── Runner ───────────────────────────────────────────────────────────────────
def launch(cmd: str | list[str], logfile: Path | str, timeout_s: float | None = None, *,
           stall_s: float | None = None,
           startup_stall_s: float = DEFAULT_STARTUP_STALL_S,
           watch_dir: Path | None = None,
           progress: "ProgressReporter | None" = None) -> int:
    """Run the editor command, its output to logfile, and wait for it to end.

    Without stall_s it is a plain wait, ended by timeout_s if given; with it, the freeze watchdog
    (_wait_with_watchdog) watches the log and watch_dir and kills an editor that stalls. Ctrl+C
    during the wait kills the editor. A KeyboardInterrupt or error before the wait (Popen)
    propagates.

    Parameters
    ----------
    cmd : str | list[str]
        build_command's command.
    logfile : Path | str
        Where the editor's stdout and stderr go (the file is truncated first).
    timeout_s : float | None
        A total wall-clock ceiling, or None for none.
    stall_s : float | None
        The watchdog's window once output is flowing; None turns the watchdog off.
    startup_stall_s : float
        The watchdog's window before the first frame.
    watch_dir : Path | None
        The output tree the watchdog watches (sensor_output_dir), or None for the log alone.
    progress : ProgressReporter | None
        Prints progress from the watchdog's loop, or None.

    Returns
    -------
    int
        The editor's exit code; RC_TIMEOUT (124) or RC_STALL (125) when it was killed by the
        ceiling or the watchdog; 130 when Ctrl+C killed it.
    """
    shown = cmd if isinstance(cmd, str) else " ".join(cmd)
    print(f"Launching:\n  {shown}\n")
    print(f"Log: {logfile}\nWaiting for Unreal Engine to finish...")
    # shell=False on purpose, and the cmd TYPE is per-platform (build_command).
    # Windows: a fully-quoted raw string, passed straight to CreateProcess as
    # lpCommandLine — cmd.exe never sees it, so % & | ^ can't be mangled or
    # injected; UE needs quotes around the -ExecCmds VALUE, which
    # subprocess.list2cmdline cannot emit (it quotes whole args and
    # backslash-escapes inner quotes, both of which UE mishandles).
    # POSIX: an argv LIST — a string here would be exec'd as a single FILENAME
    # (measured: server bring-up, 2026-07-30) — and execve takes the list with no
    # re-quoting layer. The "Windows-run tool" scope (owner, 2026-07-06) was
    # widened to Linux by the owner for the server sweep, 2026-07-30.
    with open(logfile, "w") as log:
        proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, shell=False)
        try:
            # stall_s is what arms the watchdog; without it this is the original
            # plain blocking wait, so existing callers (and the launch() tests)
            # keep their exact behaviour.
            if stall_s is None:
                proc.wait(timeout=timeout_s)
            else:
                rc = _wait_with_watchdog(proc, logfile, timeout_s, stall_s,
                                         startup_stall_s, watch_dir, progress)
                if rc is not None:
                    return rc
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            if progress:
                progress.finish(time.monotonic())
            print(f"*** Editor exceeded {timeout_s}s — killed. See {logfile}")
            return RC_TIMEOUT
        except KeyboardInterrupt:
            # Ctrl+C would otherwise strand a headless editor running in the
            # background. Kill it before we go, then report the interrupt.
            proc.kill()
            proc.wait()
            if progress:
                progress.finish(time.monotonic())
            print(f"\n*** Interrupted (Ctrl+C) — editor killed. See {logfile}")
            return 130
    print(f"Done (editor exit code {proc.returncode}).")
    return proc.returncode


def _print_log_tail(logfile, n: int = 40) -> None:
    try:
        from pathlib import Path as _P
        lines = _P(logfile).read_text(errors="ignore").splitlines()
        print(f"\n--- last {min(n, len(lines))} log lines ({logfile}) ---")
        for line in lines[-n:]:
            print(line)
    except OSError:
        pass


# ── Launcher shim generator ─────────────────────────────────────────────────
_BAT_TEMPLATE = r"""@echo off
REM Auto-generated launcher — calls the RealisticSensors render workflow.
REM Re-generate with:  python run_workflow.py <config> --generate-launcher <dir>

python "{workflow_script}" "{config}" %*
if errorlevel 1 pause
"""

_SH_TEMPLATE = """#!/usr/bin/env bash
# Auto-generated launcher — calls the RealisticSensors render workflow.
# Re-generate with:  python run_workflow.py <config> --generate-launcher <dir>

python3 "{workflow_script}" "{config}" "$@"
"""


def generate_launcher(output_dir: Path, workflow_script: Path, config: Path) -> None:
    """Write a double-clickable .bat or .sh shim into output_dir.

    render.bat on Windows; render.sh, made executable, elsewhere. It runs this workflow script on
    the config, passing its own arguments on.

    Parameters
    ----------
    output_dir : Path
        The folder to write into.
    workflow_script : Path
        This run_workflow.py.
    config : Path
        The config file.
    """
    context = {
        "workflow_script": workflow_script,
        "config": config,
    }

    if IS_WINDOWS:
        out = output_dir / "render.bat"
        out.write_text(_BAT_TEMPLATE.format(**context))
        print(f"Generated: {out}")
    else:
        out = output_dir / "render.sh"
        out.write_text(_SH_TEMPLATE.format(**context))
        # chmod +x
        out.chmod(out.stat().st_mode | stat.S_IEXEC | stat.S_IXGRP | stat.S_IXOTH)
        print(f"Generated: {out}  (chmod +x applied)")


# ── CLI ──────────────────────────────────────────────────────────────────────
def main() -> None:
    """Run the workflow from the command line: write a launcher, or validate, launch and judge a run.

    A run ends with its verdict (finish_run): on 0 the result is printed; otherwise the result
    and the log's last 40 lines, and the process exits with the code. A launch that raised ends
    by that exception, with the code timing.json recorded (end_after_launch_error).
    """
    parser = argparse.ArgumentParser(
        description="RealisticSensors — build a Level Sequence from JSON and optionally render.",
    )
    parser.add_argument("config",                            help="Path to JSON config (absolute or relative to cwd).")
    parser.add_argument("--ue-path",                         help="Override ue_path from config.")
    parser.add_argument("--no-editor",  action="store_true", help="Override show_editor to false.")
    parser.add_argument("--no-render",  action="store_true", help="Override render to false.")
    parser.add_argument("--generate-launcher", metavar="DIR",
                        help="Write a .bat/.sh shim to DIR and exit.")
    parser.add_argument("--timeout", type=float, default=None, metavar="SEC",
                        help="Hard ceiling on total editor wall-clock. Default: none. "
                             "The stall watchdog is the real protection; set this only when "
                             "you want a guaranteed upper bound (unattended batch, CI).")
    parser.add_argument("--stall-timeout", type=float, default=DEFAULT_RENDER_STALL_S,
                        metavar="SEC",
                        help=f"Kill the editor after this long with no log AND no frame output, "
                             f"once rendering has started (default: {DEFAULT_RENDER_STALL_S:.0f}).")
    parser.add_argument("--startup-timeout", type=float, default=DEFAULT_STARTUP_STALL_S,
                        metavar="SEC",
                        help=f"Same, but before the first frame appears — covers editor boot and "
                             f"shader compilation (default: {DEFAULT_STARTUP_STALL_S:.0f}).")
    parser.add_argument("--progress", choices=("auto", "off"), default="auto",
                        help="Live render progress. 'auto' overwrites one line on a "
                             "terminal and prints a timestamped line every 30s when "
                             "redirected. 'off' suppresses it — what run_batch passes, "
                             "since it prints a combined per-run + batch line itself. "
                             "timing.json is written either way.")

    args = parser.parse_args()

    # Load config → check it → merge defaults → apply CLI overrides
    config   = resolve_config(args.config)
    # Before anything reads the config: a bad one (a syntax error, a file that is not UTF-8, a "time":
    # null dilation key) ends here with the validator's FAIL lines, not in a traceback from reading it.
    # Writing a launcher (--generate-launcher) does not check it, as before.
    if not args.generate_launcher:
        validate_config(_HERE / "validate_json.py", config)
    settings = load_workflow_settings(config)
    settings = apply_cli_overrides(settings, args)

    # Locate the project first — its EngineAssociation says which engine version is right.
    project_dir, project_file = find_project()

    # ue_path resolution (first match wins). CLI and config values are already in `settings`
    # at this point, and are taken as named; else the project's own engine, wherever it is found.
    if not settings.get("ue_path"):
        settings["ue_path"] = find_engine(project_file)

    # Discover paths using the final ue_path
    paths   = discover_paths(Path(settings["ue_path"]), project_dir, project_file)
    logfile = resolve_logfile(paths["project_dir"], settings["log_dir"])

    # ── Generate launcher mode ───────────────────────────────────────────
    if args.generate_launcher:
        launcher_dir = Path(args.generate_launcher).resolve()
        if not launcher_dir.is_dir():
            sys.exit(f"ERROR: Not a directory: {launcher_dir}")
        workflow_script = Path(__file__).resolve()
        generate_launcher(launcher_dir, workflow_script, config)
        return

    # ── Normal run ───────────────────────────────────────────────────────
    print("RealisticSensors Workflow")
    print(f"  Project : {paths['project_file']}")
    print(f"  Config  : {config}")
    print(f"  UE      : {settings['ue_path']}")
    print(f"  Render  : {settings['render']}")
    print(f"  Editor  : {settings['show_editor']}")
    print(f"  Log     : {logfile}")
    print(f"  Watchdog: stall {args.stall_timeout:.0f}s / startup {args.startup_timeout:.0f}s"
          + (f", ceiling {args.timeout:.0f}s" if args.timeout else ", no total ceiling"))
    print()

    total = expected_frames(config)
    print(f"Frames: {total if total else 'unknown'}\n")

    result_file = logfile.parent / "render_result.json"
    try:
        result_file.unlink()          # clear any stale result before launch
    except OSError:
        pass

    cmd = build_command(paths, config, settings, result_file=result_file)
    # No total ceiling by default (see the freeze-watchdog note above): a fixed
    # wall-clock limit was killing healthy series renders, and the failure it was
    # meant to catch — a wedged editor — is caught directly by watching output.
    # NOTE: the watchdog cannot see a render that keeps PRODUCING frames forever
    # (a bad length_seconds or runaway dilation curve). The exact guard for that is
    # a frame-count bound against dilation.expected_frames(fps), deliberately
    # deferred; --timeout is the blunt stand-in until then.
    watch_dir = sensor_output_dir(config, paths["project_dir"])
    reporter  = (ProgressReporter(logfile, total, label=config.stem)
                 if args.progress == "auto" else None)

    started_wall = time.time()        # for timing.json's "started" only; never compared with file times
    started_mono = time.monotonic()
    editor_rc: int | None = None     # None: launch() never returned one
    launch_error: BaseException | None = None
    frames_since: float | None = None   # None: no stamp, so this run's frames cannot be told from older ones
    try:
        # Inside the try: a refused or failed stamp is a pre-launch failure, recorded in timing.json like launch()'s.
        frames_since = write_launch_stamp(logfile.parent, render_output_dir(config, paths["project_dir"]))
        editor_rc = launch(cmd, logfile,
                           timeout_s=args.timeout,
                           stall_s=args.stall_timeout,
                           startup_stall_s=args.startup_timeout,
                           watch_dir=watch_dir,
                           progress=reporter)
    except BaseException as e:     # recorded in timing.json below, then the run ends by it
        launch_error = e
    finally:
        # In a finally block on purpose: a run that was killed, stalled, or
        # Ctrl+C'd is exactly the run whose cost you want recorded. A timing file
        # that only appears on success cannot tell you how long the failures took,
        # which is most of what you need when a sweep is running slower than
        # planned. Both counts survive a killed run: the ticks come from the log
        # and the frames from the output tree, so neither needs render_result.json.
        # The run is JUDGED here too, before the file is written: its `exit_code` is
        # the code this process exits with (finish_run), beside the editor's.
        frames_rendered = (count_rendered_frames(render_output_dir(config, paths["project_dir"]), since=frames_since)
                           if frames_since is not None else None)
        exit_code, message = finish_run(result_file, editor_rc, frames_rendered, launch_error=launch_error,
                                        timing_path=logfile.parent / "timing.json",
                                        run_id=config.stem,
                                        started_wall=started_wall,
                                        total_s=time.monotonic() - started_mono,
                                        frames_expected=total,
                                        engine_ticks_seen=read_log_ticks(logfile),
                                        ue_path=str(settings["ue_path"]),
                                        logfile=logfile)

    # The run ends by launch()'s exception with the code timing.json recorded (exit_code_of,
    # end_after_launch_error).
    if launch_error is not None:
        end_after_launch_error(launch_error, exit_code)

    print(f"\nResult: {message}")
    if exit_code != 0:
        _print_log_tail(logfile)
        sys.exit(exit_code)


if __name__ == "__main__":
    main()
