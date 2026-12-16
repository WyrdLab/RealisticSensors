"""The scene tool's way back, without an editor: the tool's own backup_and_save (Content/Python/thermal_branch_scene.py,
with a stand-in for the editor's module) and the restore (Content/Python/thermal_branch_restore.py) on throw-away files.

A restore puts the originals back, deletes what the tool made, checks each file by its sha256 and retires its manifest.
It refuses, naming the file and touching nothing, when: a file was edited after the tool; a file the tool made was
edited since; a save died and left no record of what it wrote; the project folder given is not the project; a backup is damaged or missing; a manifest path leaves the
project. `--force` overwrites an edited file and names it. The tool, run again on a restored backup folder, backs up the
user's version; run again on a file edited since it left it, it refuses."""
import hashlib
import importlib.util
import json
import pathlib
import sys
import types
from unittest import mock

import pytest

_PY = pathlib.Path(__file__).resolve().parents[1] / "Content" / "Python"


def _load(name):
    spec = importlib.util.spec_from_file_location(name, _PY / (name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


restore_mod = _load("thermal_branch_restore")


def _sha(data):
    return hashlib.sha256(data).hexdigest()


class _Package:
    def __init__(self, name, data):
        self.name, self.data = name, data

    def get_name(self):
        return self.name


@pytest.fixture
def env(tmp_path, monkeypatch):
    """A project with one asset M (b"v1"), a backup folder, and `tool(data)`: the scene tool's backup_and_save saving M
    with data and making a new asset Copy."""
    project = tmp_path / "proj"
    (project / "Content").mkdir(parents=True)
    unreal = mock.MagicMock()
    unreal.Paths.convert_relative_path_to_full.side_effect = lambda p: p
    unreal.Paths.project_dir.return_value = str(project)
    unreal.Paths.project_content_dir.return_value = str(project / "Content")

    def save(packages, _only_dirty):
        for p in packages:
            (project / "Content" / (p.name[len("/Game/"):] + ".uasset")).write_bytes(p.data)
        return True

    unreal.EditorLoadingAndSavingUtils.save_packages.side_effect = save
    build = types.ModuleType("thermal_branch_build")
    build.OUT_DIR, build.LOG = str(tmp_path / "out"), []
    monkeypatch.setitem(sys.modules, "unreal", unreal)
    monkeypatch.setitem(sys.modules, "thermal_branch_build", build)
    scene = _load("thermal_branch_scene")
    backup = tmp_path / "backup"
    asset = project / "Content" / "M.uasset"
    asset.write_bytes(b"v1")

    def tool(data):
        report = {"backed_up": [], "new_files": [], "saved_packages": []}
        scene.backup_and_save(str(backup), [_Package("/Game/M", data), _Package("/Game/Copy", b"copy")], report)
        return report

    return types.SimpleNamespace(project=project, backup=backup, asset=asset, copy=project / "Content" / "Copy.uasset",
                                 tool=tool, tmp=tmp_path)


def _restore(env, *extra, project=None):
    rc = restore_mod.main([str(env.backup), "--project", str(project or env.project), *extra])
    return rc, json.loads((env.backup / "restore_result.json").read_text())


def _refused(result):
    return {rel for rel, _ in result["refused"]}


def test_restore_puts_back_deletes_checks_and_retires(env):
    env.tool(b"v1+switch")
    manifest = json.loads((env.backup / "manifest.json").read_text())
    assert manifest["files"]["Content/M.uasset"] == {"original": _sha(b"v1"), "left": _sha(b"v1+switch")}
    assert manifest["new_files"] == {"Content/Copy.uasset": _sha(b"copy")}
    rc, result = _restore(env)
    assert rc == 0
    assert env.asset.read_bytes() == b"v1" and not env.copy.exists()
    assert result["restored"] == ["Content/M.uasset"] and result["removed"] == ["Content/Copy.uasset"]
    assert not (env.backup / "manifest.json").exists(), "a completed restore retires its manifest"
    assert (pathlib.Path(result["retired_to"]) / "manifest.json").is_file()


def test_tool_again_after_a_restore_backs_up_the_users_version(env):
    env.tool(b"v1+switch")
    assert _restore(env)[0] == 0
    env.asset.write_bytes(b"v2 user work")
    assert env.tool(b"v2+switch")["backed_up"] == ["Content/M.uasset"]
    assert _restore(env)[0] == 0
    assert env.asset.read_bytes() == b"v2 user work"


def test_tool_refuses_a_file_edited_since_it_left_it(env):
    env.tool(b"v1+switch")
    env.asset.write_bytes(b"v1+switch+user work")
    with pytest.raises(RuntimeError, match="Content/M.uasset"):
        env.tool(b"v1+switch again")
    assert env.asset.read_bytes() == b"v1+switch+user work"


@pytest.mark.parametrize("what", ["edited", "copy edited"])
def test_an_edit_since_the_tool_is_refused_and_force_names_it(env, what):
    env.tool(b"v1+switch")
    edited = env.asset if what == "edited" else env.copy
    edited.write_bytes(b"user work")
    rc, result = _restore(env)
    assert rc == 1 and _refused(result) == {"Content/" + edited.name}
    assert edited.read_bytes() == b"user work"
    assert env.copy.exists() and (env.backup / "manifest.json").exists(), "nothing touched"
    if what == "edited":
        assert env.asset.read_bytes() == b"user work"
    rc, result = _restore(env, "--force")
    assert rc == 0 and [rel for rel, _ in result["forced"]] == ["Content/" + edited.name]
    assert env.asset.read_bytes() == b"v1" and not env.copy.exists()


def test_a_folder_that_is_not_the_project_is_refused(env):
    env.tool(b"v1+switch")
    rc, result = _restore(env, project=env.tmp)
    assert rc == 1 and "Content/M.uasset" in _refused(result)
    assert not (env.tmp / "Content").exists()
    assert env.asset.read_bytes() == b"v1+switch" and env.copy.exists()


@pytest.mark.parametrize("damage", ["damaged", "missing"])
def test_a_bad_backup_is_refused_before_anything_is_overwritten(env, damage):
    env.tool(b"v1+switch")
    kept = env.backup / "Content" / "M.uasset"
    if damage == "damaged":
        kept.write_bytes(b"garbage")
    else:
        kept.unlink()
    rc, result = _restore(env)
    assert rc == 1 and _refused(result) == {"Content/M.uasset"}
    assert env.asset.read_bytes() == b"v1+switch" and env.copy.exists()


@pytest.mark.parametrize("rel", ["../victim.uasset", "/abs/victim.uasset"])
def test_a_manifest_path_that_leaves_the_project_is_refused(env, rel):
    env.tool(b"v1+switch")
    victim = env.tmp / "victim.uasset"
    victim.write_bytes(b"not the tool's")
    manifest = json.loads((env.backup / "manifest.json").read_text())
    manifest["new_files"][rel] = None
    (env.backup / "manifest.json").write_text(json.dumps(manifest))
    rc, result = _restore(env)
    assert rc == 1 and rel in _refused(result)
    assert victim.exists() and env.copy.exists() and env.asset.read_bytes() == b"v1+switch"


@pytest.mark.parametrize("written", ["copy", "asset"])
def test_a_save_that_dies_is_named_and_restored_only_with_force(env, written):
    """A save that died left no sha256 of what it wrote: a file it may have written that is not the original (a made
    file that is there, a changed file that differs from its original) is named and refused without --force."""
    def die(_packages, _only_dirty):
        (env.copy if written == "copy" else env.asset).write_bytes(b"half a save")
        raise RuntimeError("the editor died in the save")

    sys.modules["unreal"].EditorLoadingAndSavingUtils.save_packages.side_effect = die
    with pytest.raises(RuntimeError):
        env.tool(b"v1+switch")
    manifest = json.loads((env.backup / "manifest.json").read_text())
    assert "Content/Copy.uasset" in manifest["new_files"], "the made files are on record"
    named = "Content/Copy.uasset" if written == "copy" else "Content/M.uasset"
    rc, result = _restore(env)
    assert rc == 1 and _refused(result) == {named}
    assert (env.copy if written == "copy" else env.asset).read_bytes() == b"half a save", "nothing touched"
    rc, result = _restore(env, "--force")
    assert rc == 0 and [rel for rel, _ in result["forced"]] == [named]
    assert not env.copy.exists() and env.asset.read_bytes() == b"v1"
