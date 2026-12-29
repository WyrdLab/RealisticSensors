"""The headless runner launches the UE 5.9 editor under UE_ROOT by default and REFUSES any other version
unless told to.

Before this, ``run_stage_headless.sh`` defaulted to UE 5.7 when ``UE_EXE`` was unset, and the
failure mode of a wrong engine is a SILENT plugin-module skip that shows up as a hang in the RPC
poll (a BuildId mismatch; ``ue_engine_pin.sh`` has the history). Every test here runs the real
shell over a FAKE engine tree — an empty ``UnrealEditor.exe`` and a ``Build.version`` — so no
engine is involved. The end-to-end cases put a fake ``cmd.exe`` first on PATH: the runner's first
action after the check is ``taskkill`` through ``cmd.exe``, so the shim both protects a real editor
and PROVES the refusal came before anything was killed or launched.

Seen red against the runner before the engine pin (a 5.7 engine ran: the shim recorded the taskkill and the
launch was attempted) — evidence in the thermal host project's evidence folder, ``item4_engine_pin_red.txt``.
"""
from __future__ import annotations

import json
import os
import pathlib
import shutil
import subprocess

import pytest

SCRIPTS = pathlib.Path(__file__).resolve().parents[1] / "scripts"
PIN = SCRIPTS / "ue_engine_pin.sh"
RUNNER = SCRIPTS / "run_stage_headless.sh"

pytestmark = pytest.mark.skipif(shutil.which("bash") is None, reason="needs bash")

#: The host project the runner boots: the folder two levels above RS (``run_stage_headless.sh`` PROJECT_ROOT).
HOST = SCRIPTS.parents[4]
needs_host = pytest.mark.skipif(not any(HOST.glob("*.uproject")),
                                reason="needs a host project: no .uproject two levels above RS (RS checked out alone)")
needs_host_binaries = pytest.mark.skipif(
    not (HOST / "Binaries" / "Win64" / "UnrealEditor.modules").is_file(),
    reason="needs a built host project: no Binaries/Win64/UnrealEditor.modules in the folder two levels above RS")


def _modules(path, build_id):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps({"BuildId": build_id, "Modules": {}}))


def _engine(tmp_path, name, major, minor, patch=0, cl=12345, build_version=True, build_id="B-1"):
    """A fake engine root: <tmp>/<name>/Engine/{Binaries/Win64/UnrealEditor.exe + .modules,
    Build/Build.version}."""
    root = tmp_path / name
    exe = root / "Engine" / "Binaries" / "Win64" / "UnrealEditor.exe"
    exe.parent.mkdir(parents=True)
    exe.write_text("")
    if build_id is not None:
        _modules(exe.parent / "UnrealEditor.modules", build_id)
    if build_version:
        bv = root / "Engine" / "Build" / "Build.version"
        bv.parent.mkdir(parents=True)
        bv.write_text(json.dumps({"MajorVersion": major, "MinorVersion": minor,
                                  "PatchVersion": patch, "Changelist": cl,
                                  "BranchName": "++UE5+Release-%d.%d" % (major, minor)}))
    return exe


def _check(exe, env_extra=None):
    env = {k: v for k, v in os.environ.items() if k != "RS_UE_VERSION_OVERRIDE"}
    env.update(env_extra or {})
    return subprocess.run(["bash", "-c", f'source "{PIN}"; rs_check_engine "$1"', "_", str(exe)],
                          capture_output=True, text=True, env=env, timeout=30)


def test_the_default_is_the_editor_under_ue_root():
    # Sourced only (nothing launched): the harness's guard override (conftest.py) is removed to read the default.
    env = {k: v for k, v in os.environ.items() if k not in ("RS_UE_DEFAULT_EXE", "UE_ROOT")}
    read = ["bash", "-c", f'source "{PIN}"; echo "$RS_UE_DEFAULT_EXE|$RS_UE_EXPECTED"']
    out = subprocess.run(read, capture_output=True, text=True, timeout=30, env={**env, "UE_ROOT": "/x/My UE"})
    assert out.stdout.strip() == "/x/My UE/Engine/Binaries/Win64/UnrealEditor.exe|5.9"
    out = subprocess.run(read, capture_output=True, text=True, timeout=30, env=env)
    assert out.stdout.strip() == "|5.9"            # no engine named: no guess at an install folder


@needs_host
def test_the_runner_refuses_when_no_engine_is_named():
    env = {k: v for k, v in os.environ.items() if k not in ("UE_EXE", "UE_ENGINE_EXE", "UE_ROOT", "RS_PACKAGED_EXE")}
    # "${RS_UE_DEFAULT_EXE:-...}" reads an empty value as unset, so with no UE_ROOT the default stays empty.
    r = subprocess.run(["bash", str(RUNNER), "S00_None"], capture_output=True, text=True, timeout=60,
                       env={**env, "RS_UE_DEFAULT_EXE": ""})
    assert r.returncode == 2 and "UE_ROOT" in r.stderr, r.stdout + r.stderr
    assert "launching UE" not in r.stdout


def test_the_default_engine_is_overridable_and_the_harness_overrides_it():
    """A case that falls through to the default must hit a FAKE, never the real editor."""
    out = subprocess.run(["bash", "-c", f'source "{PIN}"; echo "$RS_UE_DEFAULT_EXE"'], capture_output=True,
                         text=True, timeout=30, env={**os.environ, "RS_UE_DEFAULT_EXE": "/x/Engine/Binaries/Win64/U.exe"})
    assert out.stdout.strip() == "/x/Engine/Binaries/Win64/U.exe"
    assert "Program Files" not in os.environ.get("RS_UE_DEFAULT_EXE", "Program Files"), \
        "conftest.py must point RS_UE_DEFAULT_EXE at a fake for the whole session"


def test_ue59_passes_and_prints_path_and_build_version(tmp_path):
    exe = _engine(tmp_path, "UE_5.9", 5, 9, 2, 56702186)
    r = _check(exe)
    assert r.returncode == 0, r.stderr
    assert f"engine: {exe}" in r.stdout
    assert "Build.version: 5.9.2 CL 56702186" in r.stdout


def test_another_version_is_refused(tmp_path):
    r = _check(_engine(tmp_path, "UE_5.7", 5, 7, 4))
    assert r.returncode == 1
    assert "REFUSING" in r.stderr and "5.7.4" in r.stderr
    assert "RS_UE_VERSION_OVERRIDE=5.7" in r.stderr        # says how to proceed deliberately


def test_the_folder_name_is_not_the_version(tmp_path):
    """A folder named UE_5.9 holding a 5.7 engine is a 5.7 engine: Build.version decides."""
    r = _check(_engine(tmp_path, "UE_5.9", 5, 7, 4))
    assert r.returncode == 1 and "REFUSING" in r.stderr


def test_matching_override_allows_that_version_only(tmp_path):
    exe = _engine(tmp_path, "UE_5.7", 5, 7, 4)
    ok = _check(exe, {"RS_UE_VERSION_OVERRIDE": "5.7"})
    assert ok.returncode == 0 and "WARNING" in ok.stderr
    wrong = _check(exe, {"RS_UE_VERSION_OVERRIDE": "5.6"})   # an override is not a blanket bypass
    assert wrong.returncode == 1


def test_unreadable_version_is_refused(tmp_path):
    r = _check(_engine(tmp_path, "UE_5.9", 5, 9, build_version=False))
    assert r.returncode == 2 and "cannot read" in r.stderr


def test_a_wrapper_is_not_an_engine(tmp_path):
    wrapper = tmp_path / "launch_ue_ros.sh"
    wrapper.write_text("#!/bin/sh\n")
    r = _check(wrapper)
    assert r.returncode == 2 and "UE_ENGINE_EXE" in r.stderr


# ------------------------------------------------------------------ the runner itself

def _run_runner(tmp_path, env_extra):
    shim_dir = tmp_path / "shim"
    shim_dir.mkdir()
    marker = tmp_path / "cmd_exe_called"
    shim = shim_dir / "cmd.exe"
    shim.write_text(f'#!/bin/sh\necho "$@" >> "{marker}"\nexit 0\n')
    shim.chmod(0o755)
    env = {k: v for k, v in os.environ.items()
           if k not in ("UE_EXE", "UE_ENGINE_EXE", "RS_UE_VERSION_OVERRIDE")}
    env["PATH"] = f"{shim_dir}{os.pathsep}{env.get('PATH', '')}"
    env.update(env_extra)
    r = subprocess.run(["bash", str(RUNNER), "S00_Static"], capture_output=True, text=True,
                       env=env, timeout=60)
    # Whatever the case, the runner never names a real engine as what it launches.
    for line in r.stdout.splitlines():
        if "launching UE:" in line:
            assert str(tmp_path) in line, f"the runner launched something outside the test's fakes: {line}"
    return r, marker


@needs_host
def test_runner_refuses_a_57_engine_before_killing_or_launching(tmp_path):
    exe = _engine(tmp_path, "UE_5.7", 5, 7, 4)
    r, marker = _run_runner(tmp_path, {"UE_EXE": str(exe)})
    assert r.returncode == 2, r.stdout + r.stderr
    assert "REFUSING" in r.stderr
    assert not marker.exists(), "the runner reached taskkill/launch with a refused engine"
    assert "launching UE" not in r.stdout


@needs_host
def test_runner_checks_the_engine_behind_a_wrapper(tmp_path):
    """UE_EXE a wrapper, UE_ENGINE_EXE the engine it launches: the ENGINE is what is checked."""
    wrapper = tmp_path / "launch_ue_ros.sh"
    wrapper.write_text("#!/bin/sh\nexit 0\n")
    exe = _engine(tmp_path, "UE_5.7", 5, 7, 4)
    r, marker = _run_runner(tmp_path, {"UE_EXE": str(wrapper), "UE_ENGINE_EXE": str(exe)})
    assert r.returncode == 2 and "REFUSING" in r.stderr
    assert not marker.exists()


# ------------------------------------------------------------------ BuildId

def _project(tmp_path, project_id="B-1", plugin_ids=("B-1", "B-1")):
    proj = tmp_path / "Proj"
    _modules(proj / "Binaries" / "Win64" / "UnrealEditor.modules", project_id)
    for i, bid in enumerate(plugin_ids):
        (proj / "Plugins" / f"P{i}").mkdir(parents=True)
        (proj / "Plugins" / f"P{i}" / f"P{i}.uplugin").write_text("{}")
        _modules(proj / "Plugins" / f"P{i}" / "Binaries" / "Win64" / "UnrealEditor.modules", bid)
    return proj


def _ids(exe, proj):
    return subprocess.run(["bash", "-c", f'source "{PIN}"; rs_check_build_ids "$1" "$2"', "_",
                           str(exe), str(proj)], capture_output=True, text=True, timeout=30)


def test_matching_build_ids_pass(tmp_path):
    r = _ids(_engine(tmp_path, "UE_5.9", 5, 9, 2), _project(tmp_path))
    assert r.returncode == 0, r.stderr
    assert "engine BuildId B-1" in r.stdout


def test_a_same_version_engine_with_another_build_id_is_refused(tmp_path):
    """The 5.9.0 source tree is Major.Minor 5.9 and passes the version check; its BuildId does not
    match binaries built by the 5.9.3 binary engine, and that is what UE compares."""
    r = _ids(_engine(tmp_path, "UnrealEngine", 5, 9, 0, build_id="c12708cb-source"), _project(tmp_path))
    assert r.returncode == 1
    assert "REFUSING" in r.stderr and "BuildId mismatch" in r.stderr and "Plugins/P0" in r.stderr


def test_one_plugin_built_elsewhere_is_named(tmp_path):
    r = _ids(_engine(tmp_path, "UE_5.9", 5, 9, 2), _project(tmp_path, plugin_ids=("B-1", "B-OLD")))
    assert r.returncode == 1 and "P1" in r.stderr and "P0" not in r.stderr


def _plugin(root, build_id):
    """A plugin folder <root>: its .uplugin and a binary set at <root>/Binaries/Win64."""
    root.mkdir(parents=True, exist_ok=True)
    (root / f"{root.name}.uplugin").write_text("{}")
    _modules(root / "Binaries" / "Win64" / "UnrealEditor.modules", build_id)


def test_a_nested_plugin_built_elsewhere_is_named(tmp_path):
    """Unreal finds a plugin at any depth under Plugins/ (a submodule holding several: Plugins/<Group>/<Plugin>)."""
    proj = _project(tmp_path)
    _plugin(proj / "Plugins" / "Group" / "Inner", "B-OLD")
    r = _ids(_engine(tmp_path, "UE_5.9", 5, 9, 2), proj)
    assert r.returncode == 1, r.stdout + r.stderr
    assert "BuildId mismatch" in r.stderr and "Plugins/Group/Inner" in r.stderr and "P0" not in r.stderr


def test_a_nested_plugin_that_matches_is_counted(tmp_path):
    proj = _project(tmp_path)
    _plugin(proj / "Plugins" / "Group" / "Inner", "B-1")
    r = _ids(_engine(tmp_path, "UE_5.9", 5, 9, 2), proj)
    assert r.returncode == 0, r.stderr
    assert "project + 3 plugin binary set(s) match" in r.stdout


def test_a_plugin_below_another_plugins_folder_is_not_looked_for(tmp_path):
    """The walk stops at a .uplugin: a plugin's own tree is not searched (it is huge), so a plugin inside it is not
    compared."""
    proj = _project(tmp_path)
    _plugin(proj / "Plugins" / "P", "B-1")
    _plugin(proj / "Plugins" / "P" / "Source" / "Inner", "B-OLD")
    r = _ids(_engine(tmp_path, "UE_5.9", 5, 9, 2), proj)
    assert r.returncode == 0, r.stderr
    assert "project + 3 plugin binary set(s) match" in r.stdout


def test_a_linked_plugin_folder_is_followed(tmp_path):
    """A plugin folder that is a symlink (an NTFS junction reads as one through /mnt) is a plugin like any other."""
    proj = _project(tmp_path)
    _plugin(tmp_path / "Elsewhere" / "Linked", "B-OLD")
    (proj / "Plugins" / "Linked").symlink_to(tmp_path / "Elsewhere" / "Linked", target_is_directory=True)
    r = _ids(_engine(tmp_path, "UE_5.9", 5, 9, 2), proj)
    assert r.returncode == 1, r.stdout + r.stderr
    assert "BuildId mismatch" in r.stderr and "Plugins/Linked" in r.stderr


@pytest.mark.parametrize("skipped", [".hidden", "Content", "content"])
def test_dot_folders_and_Content_are_not_searched(tmp_path, skipped):
    """No plugin is found under a Content folder in any case (as Unreal's own discovery); dot-folders are skipped for cost."""
    proj = _project(tmp_path)
    _plugin(proj / "Plugins" / "Group" / skipped / "X", "B-OLD")
    r = _ids(_engine(tmp_path, "UE_5.9", 5, 9, 2), proj)
    assert r.returncode == 0, r.stderr
    assert "project + 2 plugin binary set(s) match" in r.stdout


def test_the_projects_own_binaries_built_elsewhere_are_named(tmp_path):
    r = _ids(_engine(tmp_path, "UE_5.9", 5, 9, 2), _project(tmp_path, project_id="B-OLD"))
    assert r.returncode == 1, r.stdout + r.stderr
    assert "BuildId mismatch with the engine (B-1): Binaries/Win64/UnrealEditor.modules: BuildId B-OLD" in r.stderr
    assert "Plugins/P" not in r.stderr.split("BuildId mismatch")[1]      # the temp path itself may hold "Plugins/"


def test_a_project_without_binaries_of_its_own_says_so(tmp_path):
    proj = _project(tmp_path)
    (proj / "Binaries" / "Win64" / "UnrealEditor.modules").unlink()
    r = _ids(_engine(tmp_path, "UE_5.9", 5, 9, 2), proj)
    assert r.returncode == 0, r.stderr
    assert "2 plugin binary set(s) match; the project has no binaries of its own" in r.stdout
    assert "project +" not in r.stdout


def test_unreadable_build_ids_are_refused(tmp_path):
    assert _ids(_engine(tmp_path, "UE_5.9", 5, 9, 2, build_id=None), _project(tmp_path)).returncode == 2
    empty = tmp_path / "Unbuilt"
    empty.mkdir()
    assert _ids(_engine(tmp_path, "UE_5.9b", 5, 9, 2), empty).returncode == 2


@needs_host_binaries
@needs_host
def test_runner_refuses_a_59_engine_with_a_foreign_build_id(tmp_path):
    """End to end against the REAL project's binaries: version 5.9 passes, the BuildId does not."""
    exe = _engine(tmp_path, "UE_5.9", 5, 9, 0, build_id="not-this-projects")
    r, marker = _run_runner(tmp_path, {"UE_EXE": str(exe)})
    assert r.returncode == 2, r.stdout + r.stderr
    assert "BuildId mismatch" in r.stderr
    assert not marker.exists()


@needs_host
def test_runner_checks_UE_EXE_when_it_is_an_engine(tmp_path):
    """UE_EXE an engine binary + a different UE_ENGINE_EXE: ambiguous, refused — the check must be
    of the engine that is LAUNCHED. Old: it checked UE_ENGINE_EXE and launched UE_EXE."""
    launched = _engine(tmp_path, "UE_5.7", 5, 7, 4)
    other = _engine(tmp_path, "UE_5.9", 5, 9, 2)
    r, marker = _run_runner(tmp_path, {"UE_EXE": str(launched), "UE_ENGINE_EXE": str(other)})
    assert r.returncode == 2 and "UE_ENGINE_EXE names another" in r.stderr
    assert "a wrapper" not in r.stdout
    assert not marker.exists()


# ------------------------------------------------------------------ target receipts

def _receipt(proj, name, patch, cl):
    path = proj / "Binaries" / "Win64" / f"{name}.target"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps({"TargetName": name.split("-")[0], "Version": {
        "MajorVersion": 5, "MinorVersion": 9, "PatchVersion": patch, "Changelist": cl,
        "CompatibleChangelist": 55116800, "BuildId": "55116800"}}))


def _receipts(exe, proj):
    return subprocess.run(["bash", "-c", f'source "{PIN}"; rs_check_target_receipts "$1" "$2"', "_",
                           str(exe), str(proj)], capture_output=True, text=True, timeout=30)


def test_an_editor_receipt_from_another_engine_changelist_warns_and_names_it(tmp_path):
    """Two hotfixes share a BuildId (5.8.2 and 5.8.3 did: 55116800), so only the receipt's Changelist shows a 5.9.2-built editor target."""
    proj = _project(tmp_path)
    _receipt(proj, "ProjEditor", 2, 56702186)
    r = _receipts(_engine(tmp_path, "UE_5.9", 5, 9, 3, 58210709), proj)
    assert r.returncode == 0, r.stderr
    warnings = [l for l in r.stderr.splitlines() if "WARNING" in l]
    assert len(warnings) == 1, r.stderr
    assert "ProjEditor.target" in warnings[0] and "5.9.2 CL 56702186" in warnings[0] and "CL 58210709" in warnings[0]


def test_the_editor_receipt_of_the_runners_uproject_is_the_one_checked(tmp_path):
    """Folder Proj holding Other.uproject only: the runner loads Other, so OtherEditor.target is checked."""
    proj = _project(tmp_path)
    (proj / "Other.uproject").write_text("{}")
    _receipt(proj, "OtherEditor", 2, 56702186)
    r = _receipts(_engine(tmp_path, "UE_5.9", 5, 9, 3, 58210709), proj)
    assert "OtherEditor.target" in r.stderr and "WARNING" in r.stderr


def test_a_stale_receipt_the_runner_does_not_load_is_silent(tmp_path):
    """A DebugGame editor receipt (and a game target) at 5.9.2 must not warn on every run."""
    proj = _project(tmp_path)
    _receipt(proj, "ProjEditor", 3, 58210709)
    _receipt(proj, "ProjEditor-Win64-DebugGame", 2, 56702186)
    _receipt(proj, "Proj", 2, 56702186)
    r = _receipts(_engine(tmp_path, "UE_5.9", 5, 9, 3, 58210709), proj)
    assert r.returncode == 0 and r.stdout == "" and r.stderr == ""


def test_a_matching_receipt_is_silent(tmp_path):
    proj = _project(tmp_path)
    _receipt(proj, "ProjEditor", 3, 58210709)
    r = _receipts(_engine(tmp_path, "UE_5.9", 5, 9, 3, 58210709), proj)
    assert r.returncode == 0 and r.stdout == "" and r.stderr == ""


def test_no_receipt_is_silent(tmp_path):
    r = _receipts(_engine(tmp_path, "UE_5.9", 5, 9, 3, 58210709), _project(tmp_path))
    assert r.returncode == 0 and r.stdout == "" and r.stderr == ""


@pytest.mark.parametrize("body", ["[1, 2]", '{"Version": "5.9.2"}', '{"Version": {"Changelist": 1}}', "not json", ""])
def test_a_malformed_receipt_is_silent(tmp_path, body):
    proj = _project(tmp_path)
    path = proj / "Binaries" / "Win64" / "ProjEditor.target"
    path.write_text(body)
    r = _receipts(_engine(tmp_path, "UE_5.9", 5, 9, 3, 58210709), proj)
    assert r.returncode == 0 and r.stdout == "" and r.stderr == "", r.stderr


def test_a_malformed_engine_build_version_is_silent(tmp_path):
    proj = _project(tmp_path)
    _receipt(proj, "ProjEditor", 2, 56702186)
    exe = _engine(tmp_path, "UE_5.9", 5, 9, 3, 58210709)
    (exe.parents[2] / "Build" / "Build.version").write_text("[1]")
    r = _receipts(exe, proj)
    assert r.returncode == 0 and r.stdout == "" and r.stderr == "", r.stderr


# ------------------------------------------------------------------ packaged builds (RS_PACKAGED_EXE)

def _package(tmp_path, project="Proj", target=None, staged=True):
    """A fake staged build: <pkg>/Windows/<project>.exe (bootstrap) + <project>/Binaries/Win64/<target>.exe,
    and <project>/Content/Paks when ``staged`` (what makes it a staged build, not UBT's output exe)."""
    target = target or project
    win = tmp_path / "pkg" / "Windows"
    real = win / project / "Binaries" / "Win64" / f"{target}.exe"
    real.parent.mkdir(parents=True)
    real.write_text("")
    if staged:
        (win / project / "Content" / "Paks").mkdir(parents=True)
    (win / f"{project}.exe").write_text("")
    return win / f"{project}.exe", real


def _pin(snippet, *args, env_extra=None):
    env = {k: v for k, v in os.environ.items() if k != "RS_UE_VERSION_OVERRIDE"}
    env.update(env_extra or {})
    return subprocess.run(["bash", "-c", f'source "{PIN}"; {snippet}', "_", *map(str, args)],
                          capture_output=True, text=True, env=env, timeout=30)


def test_packaged_bootstrap_resolves_to_the_game_binary(tmp_path):
    """The bootstrap starts the real binary as a CHILD — the runner must launch the real one."""
    boot, real = _package(tmp_path)
    r = _pin('rs_packaged_binary "$1"', boot)
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == str(real)
    assert _pin('rs_packaged_binary "$1"', real).stdout.strip() == str(real)


def test_packaged_binary_missing_or_unrecognised_is_refused(tmp_path):
    assert _pin('rs_packaged_binary "$1"', tmp_path / "nope.exe").returncode == 2
    boot, _ = _package(tmp_path, project="Proj", target="Other")   # bootstrap name != target name
    r = _pin('rs_packaged_binary "$1"', boot)
    assert r.returncode == 2 and "REFUSING" in r.stderr


def test_packaged_binary_outside_a_staged_build_is_refused(tmp_path):
    """UBT's own output exe (<project>/Binaries/Win64, no Content/Paks) has no cooked content: refused."""
    boot, real = _package(tmp_path, staged=False)
    for exe in (boot, real):
        r = _pin('rs_packaged_binary "$1"', exe)
        assert r.returncode == 2 and "not in a staged build" in r.stderr, r.stderr


def _check_packaged(version, env_extra=None):
    # rs_exe_product_version reads the PE resource through powershell.exe; replaced here by the stamp under test.
    return _pin(f'rs_exe_product_version() {{ echo "{version}"; }}; rs_check_packaged /x/Proj.exe',
                env_extra=env_extra)


def test_packaged_ue59_passes_and_prints_its_version():
    r = _check_packaged("5.9.2")
    assert r.returncode == 0, r.stderr
    assert "packaged engine version: 5.9.2" in r.stdout


def test_packaged_other_version_is_refused_unless_overridden():
    r = _check_packaged("5.7.4")
    assert r.returncode == 1 and "REFUSING" in r.stderr and "RS_UE_VERSION_OVERRIDE=5.7" in r.stderr
    assert _check_packaged("5.7.4", {"RS_UE_VERSION_OVERRIDE": "5.7"}).returncode == 0
    assert _check_packaged("5.7.4", {"RS_UE_VERSION_OVERRIDE": "5.6"}).returncode == 1


def test_packaged_unreadable_version_is_refused():
    assert _check_packaged("").returncode == 2
    assert _check_packaged("0.0.0").returncode == 2        # an exe with no version resource reads as 0.0.0
    assert _check_packaged("5.9.2-56702186+++UE5").returncode == 2   # only the numeric parts are accepted


def test_runner_refuses_packaged_plus_an_engine_binary_UE_EXE_before_killing_or_launching(tmp_path):
    boot, _ = _package(tmp_path)
    exe = _engine(tmp_path, "UE_5.9", 5, 9, 2)
    r, marker = _run_runner(tmp_path, {"RS_PACKAGED_EXE": str(boot), "UE_EXE": str(exe)})
    assert r.returncode == 2, r.stdout + r.stderr
    assert "UE_EXE is a binary" in r.stderr and "not a wrapper" in r.stderr
    assert not marker.exists()


@pytest.mark.parametrize("which", ["bootstrap", "binary", "unstaged game binary", "any exe", "any EXE"])
def test_runner_refuses_packaged_plus_an_exe_UE_EXE(tmp_path, which):
    """An .exe as UE_EXE would run INSTEAD of (or beside) RS_PACKAGED_EXE — only a wrapper SCRIPT may,
    so every .exe is refused, whatever its case or folder (found in review)."""
    boot, real = _package(tmp_path)
    other = tmp_path / "other" / "Proj" / "Binaries" / "Win64" / "Proj.exe"      # no Content/Paks: not staged
    other.parent.mkdir(parents=True)
    other.write_text("")
    loose = {}
    for name in ("any exe", "any EXE"):
        loose[name] = tmp_path / "tools" / ("launch_ue_ros.exe" if name == "any exe" else "Launch.EXE")
        loose[name].parent.mkdir(exist_ok=True)
        loose[name].write_text("#!/bin/sh\nexit 0\n")
        loose[name].chmod(0o755)
    ue_exe = {"bootstrap": boot, "binary": real, "unstaged game binary": other, **loose}[which]
    r, marker = _run_runner(tmp_path, {"RS_PACKAGED_EXE": str(boot), "UE_EXE": str(ue_exe)})
    assert r.returncode == 2, r.stdout + r.stderr
    assert "not a wrapper" in r.stderr
    assert not marker.exists()


@pytest.mark.parametrize("with_wrapper", [False, True])
def test_runner_refuses_packaged_plus_UE_ENGINE_EXE_before_killing_or_launching(tmp_path, with_wrapper):
    """In packaged mode UE_ENGINE_EXE is the runner's to export (= the packaged binary); a caller's value would name a
    second binary a wrapper might launch instead — refused, with or without a wrapper UE_EXE."""
    boot, real = _package(tmp_path)
    env = {"RS_PACKAGED_EXE": str(boot), "UE_ENGINE_EXE": str(real)}
    if with_wrapper:
        wrapper = tmp_path / "launch_ue_ros.sh"
        wrapper.write_text("#!/bin/sh\nexit 0\n")
        wrapper.chmod(0o755)
        env["UE_EXE"] = str(wrapper)
    r, marker = _run_runner(tmp_path, env)
    assert r.returncode == 2, r.stdout + r.stderr
    assert "RS_PACKAGED_EXE is set and so is UE_ENGINE_EXE" in r.stderr
    assert not marker.exists()


def test_runner_refuses_packaged_plus_a_missing_wrapper(tmp_path):
    boot, _ = _package(tmp_path)
    r, marker = _run_runner(tmp_path, {"RS_PACKAGED_EXE": str(boot), "UE_EXE": str(tmp_path / "no_such_wrapper.sh")})
    assert r.returncode == 2 and "not an executable file" in r.stderr, r.stdout + r.stderr
    assert not marker.exists()


def test_runner_refuses_a_missing_packaged_exe_before_killing_or_launching(tmp_path):
    r, marker = _run_runner(tmp_path, {"RS_PACKAGED_EXE": str(tmp_path / "gone" / "Proj.exe")})
    assert r.returncode == 2 and "does not exist" in r.stderr
    assert not marker.exists()


# ------------------------------------------------------------------ rs_repo_state (the package stamp's source identity)

def _git(repo, *args):
    subprocess.run(["git", "-C", str(repo), *args], check=True, capture_output=True,
                   env={**os.environ, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@t", "GIT_COMMITTER_NAME": "t",
                        "GIT_COMMITTER_EMAIL": "t@t"})


def _state(d):
    return json.loads(_pin('rs_repo_state "$1"', d).stdout)


@pytest.mark.skipif(shutil.which("git") is None, reason="needs git")
def test_repo_state_is_the_same_from_any_folder_of_the_checkout(tmp_path):
    """The packager stamps the super repo from its TOP, the runner reads it from the project SUBFOLDER: the same
    checkout must give the same state (`ls-files --others` is cwd-scoped — a top-level untracked file was missed)."""
    repo = tmp_path / "repo"
    (repo / "sub").mkdir(parents=True)
    _git(repo, "init", "-q")
    (repo / "sub" / "a.txt").write_text("a\n")
    _git(repo, "add", ".")
    _git(repo, "commit", "-q", "-m", "init")
    clean = _state(repo)
    assert clean["dirty"] is False and clean["diff_sha256"] is None and len(clean["sha"]) == 40
    (repo / "top_untracked.txt").write_text("x\n")
    top, sub = _state(repo), _state(repo / "sub")
    assert top["dirty"] is True and top == sub
    (repo / "top_untracked.txt").write_text("y\n")                  # same names, other bytes: another state
    assert _state(repo)["diff_sha256"] != top["diff_sha256"]
    (repo / "top_untracked.txt").unlink()
    (repo / "sub" / "a.txt").write_text("b\n")                       # a tracked edit
    edited = _state(repo / "sub")
    assert edited["dirty"] is True and edited["diff_sha256"] not in (None, top["diff_sha256"])


def test_repo_state_outside_a_checkout_is_unknown(tmp_path):
    assert _state(tmp_path) == {"sha": None, "tree_sha256": None, "dirty": None, "diff_sha256": None}


@pytest.mark.skipif(shutil.which("git") is None, reason="needs git")
def test_the_stamp_state_covers_build_inputs_only(tmp_path):
    """A docs/notes/Python edit (or a commit of one) leaves the project and plugin states alone; an
    edit to a build input does not."""
    repo = tmp_path / "repo"
    proj = repo / "Proj"
    for rel in ("Source/m.cpp", "Config/DefaultGame.ini", "Content/a.uasset", "Plugins/P/P.uplugin", "docs/n.md",
                "Proj.uproject", "tools/x.py"):
        f = proj / rel
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_text("v1\n")
    _git(repo, "init", "-q")
    _git(repo, "add", ".")
    _git(repo, "commit", "-q", "-m", "init")
    pst = lambda: json.loads(_pin('rs_project_state "$1"', proj).stdout)
    clean = pst()
    assert clean["dirty"] is False and clean["tree_sha256"]
    (proj / "docs" / "n.md").write_text("v2\n")          # a docs edit
    (proj / "tools" / "x.py").write_text("v2\n")         # a Python edit
    (proj / "notes.md").write_text("new\n")               # an untracked note
    assert pst() == clean
    _git(repo, "add", ".")
    _git(repo, "commit", "-q", "-m", "docs only")         # a commit touching no build input
    after_commit = pst()
    assert after_commit["tree_sha256"] == clean["tree_sha256"] and after_commit["sha"] != clean["sha"]
    (proj / "Source" / "m.cpp").write_text("v2\n")       # a build-input edit
    assert pst()["dirty"] is True
    (proj / "Source" / "m.cpp").write_text("v1\n")
    (proj / "Plugins" / "P" / "new.cpp").write_text("x\n")   # an untracked build input
    assert pst()["dirty"] is True
    (proj / "Plugins" / "P" / "new.cpp").unlink()
    (proj / "Proj.uproject").write_text("v2\n")
    _git(repo, "commit", "-q", "-am", "uproject")         # a COMMITTED build-input change moves the tree hash
    assert pst()["tree_sha256"] != clean["tree_sha256"]
