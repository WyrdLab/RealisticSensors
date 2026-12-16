"""The scene tool of branch mode (Content/Python/thermal_branch_scene.py) never stops half-way, with a stand-in for the
editor's module: a material whose edit fails its check (a failed compile, past the 64-texture limit) is put back (read
again from its file, or a copy the run made deleted), refused by name with the reason, and the run goes on with the
next material, collecting garbage between materials; only the materials it edited are saved. The report is written
whatever happens, an exception included, with what the run had done by then."""
import importlib.util
import json
import pathlib
import sys
import types
from unittest import mock

import pytest

_PY = pathlib.Path(__file__).resolve().parents[1] / "Content" / "Python"


class _Material:
    def __init__(self, path):
        self.path = path
        self.package = mock.MagicMock(name="package of " + path)
        self.package.get_name.return_value = path

    def get_path_name(self):
        return self.path + "." + self.path.rsplit("/", 1)[1]

    def get_base_material(self):
        return self

    def get_package(self):
        return self.package


class _Instance(_Material):
    pass


@pytest.fixture
def tool(tmp_path, monkeypatch):
    unreal = mock.MagicMock()
    unreal.Material, unreal.MaterialInstanceConstant = _Material, _Instance
    unreal.EditorLoadingAndSavingUtils.reload_packages.return_value = (True, "")
    build = types.ModuleType("thermal_branch_build")
    build.OUT_DIR, build.LOG = str(tmp_path / "out"), []
    monkeypatch.setitem(sys.modules, "unreal", unreal)
    monkeypatch.setitem(sys.modules, "thermal_branch_build", build)
    spec = importlib.util.spec_from_file_location("thermal_branch_scene", _PY / "thermal_branch_scene.py")
    scene = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(scene)
    return types.SimpleNamespace(scene=scene, unreal=unreal, out=tmp_path / "out")


def test_a_failed_edit_is_put_back_refused_and_the_run_goes_on(tool, monkeypatch):
    scene, unreal = tool.scene, tool.unreal
    mats = {p: _Material(p) for p in ("/Game/A_Good", "/Game/B_Bad", "/Game/C_Good")}
    unreal.EditorAssetLibrary.load_asset.side_effect = lambda p: mats[p.split(".")[0]]
    order = []

    def edit_base(target, column, entry, see_through, usage):
        order.append(target.path)
        if target.path == "/Game/B_Bad":
            entry.update(state="edited", nodes_added=12)
            raise RuntimeError("/Game/B_Bad does not compile after the edit: too many samplers 66/64")
        entry.update(state="edited", column=column)
        return True

    saved = []
    monkeypatch.setattr(scene, "edit_base", edit_base)
    monkeypatch.setattr(scene, "refusal", lambda m: None)
    monkeypatch.setattr(scene, "is_editable", lambda p: True)
    monkeypatch.setattr(scene, "is_see_through", lambda m: False)
    monkeypatch.setattr(scene, "backup_and_save", lambda d, pkgs, r: saved.extend(p.get_name() for p in pkgs))
    libs = mock.MagicMock()
    libs.column.return_value = 3
    libs.bound.return_value = []
    report = {"swept": {}, "materials": {}}
    scene.run_sweep({"materials": sorted(mats), "backup_dir": "unused"}, libs, report)

    assert order == ["/Game/A_Good", "/Game/B_Bad", "/Game/C_Good"], "the run goes on after a failed edit"
    assert report["swept"]["/Game/A_Good"] == "switched" and report["swept"]["/Game/C_Good"] == "switched"
    assert report["swept"]["/Game/B_Bad"].startswith("refused: ") and "66/64" in report["swept"]["/Game/B_Bad"]
    bad = report["materials"]["/Game/B_Bad"]
    assert bad["state"] == "refused" and "66/64" in bad["why"] and "nodes_added" not in bad
    reloaded = [c.args[0] for c in unreal.EditorLoadingAndSavingUtils.reload_packages.call_args_list]
    assert reloaded == [[mats["/Game/B_Bad"].package]], "the failed one, and only it, is read again from its file"
    assert saved == ["/Game/A_Good", "/Game/C_Good"], "only the edited materials are saved"
    assert unreal.SystemLibrary.collect_garbage.call_count >= 3, "garbage collected between materials"


def test_a_failed_edit_of_a_copy_this_run_made_deletes_the_copy(tool):
    scene, unreal = tool.scene, tool.unreal
    copy = _Material("/Game/Copies/M_Copy")
    entry = {"copied": True}
    scene.put_back_failed_edit(copy, entry, RuntimeError("past 64 textures"))
    unreal.EditorAssetLibrary.delete_asset.assert_called_once_with("/Game/Copies/M_Copy")
    unreal.EditorLoadingAndSavingUtils.reload_packages.assert_not_called()
    assert entry["state"] == "refused" and "past 64 textures" in entry["why"]


def test_the_report_is_written_when_the_run_dies(tool, monkeypatch):
    scene = tool.scene
    tool.out.mkdir()
    (tool.out / "scene_config.json").write_text(json.dumps({"maps": []}))

    def run(cfg, report):
        report["materials"]["/Game/Done"] = {"state": "edited"}
        raise RuntimeError("the editor's module failed half-way")

    monkeypatch.setattr(scene, "run", run)
    scene.main()
    result = json.loads((tool.out / "scene_result.json").read_text())
    assert result["status"] == "error" and "half-way" in result["traceback"]
    assert result["materials"] == {"/Game/Done": {"state": "edited"}}, "what the run had done is in the report"
