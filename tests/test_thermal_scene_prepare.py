"""The thermal scene tool (Content/Python/thermal_scene_prepare.py) never stops half-way, with a stand-in for the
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
    build = types.ModuleType("thermal_scene_build")
    build.OUT_DIR, build.LOG = str(tmp_path / "out"), []
    monkeypatch.setitem(sys.modules, "unreal", unreal)
    monkeypatch.setitem(sys.modules, "thermal_scene_build", build)
    spec = importlib.util.spec_from_file_location("thermal_scene_prepare", _PY / "thermal_scene_prepare.py")
    scene = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(scene)
    return types.SimpleNamespace(scene=scene, unreal=unreal, out=tmp_path / "out")


def test_a_failed_edit_is_put_back_refused_and_the_run_goes_on(tool, monkeypatch):
    scene, unreal = tool.scene, tool.unreal
    mats = {p: _Material(p) for p in ("/Game/A_Good", "/Game/B_Bad", "/Game/C_Good")}
    unreal.EditorAssetLibrary.load_asset.side_effect = lambda p: mats[p.split(".")[0]]
    order = []

    def edit_base(target, column, entry, see_through, usage, report):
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
    report = scene.new_report()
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


def test_a_mean_colour_is_written_once_and_kept_when_the_measuring_fails(tool, monkeypatch):
    scene, unreal = tool.scene, tool.unreal
    stored = {}
    unreal.MaterialEditingLibrary.get_material_instance_scalar_parameter_value.side_effect = \
        lambda i, n: stored.get(i.path, -1.0)
    unreal.MaterialEditingLibrary.set_material_instance_scalar_parameter_value.side_effect = \
        lambda i, n, v: stored.__setitem__(i.path, v)
    answer = unreal.RsColourMeasure
    measured = {"/Game/Paint": (answer.MEASURED, 0.41237, False, ""), "/Game/Car": (answer.MEASURED, 0.2, True, ""),
                "/Game/Moss": (answer.NOT_MEASURABLE, -1.0, False, "it reads the world position")}
    unreal.RsThermalBranchPinLibrary.mean_own_colour.side_effect = lambda i: measured[i.path]
    paint, car, moss, engine = (_Instance(p) for p in ("/Game/Paint", "/Game/Car", "/Game/Moss", "/Engine/Fixed"))

    first, changed = scene.new_report(), []
    scene.measure_instances([paint, car, moss, engine, paint], first, changed)
    assert [p.get_name() for p in changed] == ["/Game/Car", "/Game/Paint"]
    assert stored == {"/Game/Paint": 0.4124, "/Game/Car": 0.2}
    assert sorted(first["colour_measured"]) == ["/Game/Paint"]
    assert sorted(first["colour_vertex_white"]) == ["/Game/Car"], "vertex colour taken as white is listed apart"
    assert sorted(first["colour_unmeasured"]) == ["/Engine/Fixed", "/Game/Moss"]

    second, changed = scene.new_report(), []
    measured["/Game/Paint"] = (answer.MEASURED, 0.414, False, "")   # another run's bake: within the step
    scene.measure_instances([paint, car, moss, engine], second, changed)
    assert changed == [] and stored["/Game/Paint"] == 0.4124, "a second run changes nothing"

    third, changed = scene.new_report(), []
    for path in measured:
        measured[path] = (answer.FAILED, -1.0, False, "this editor draws nothing")
    scene.measure_instances([paint, car, moss], third, changed)
    assert changed == [] and stored == {"/Game/Paint": 0.4124, "/Game/Car": 0.2}, "a failed measuring keeps the values"
    assert sorted(third["colour_failed"]) == ["/Game/Car", "/Game/Moss", "/Game/Paint"] and not third["colour_unmeasured"]

    measured["/Game/Paint"] = (answer.NOT_MEASURABLE, -1.0, False, "it reads the world position now")
    scene.measure_instances([paint], scene.new_report(), changed)
    assert stored["/Game/Paint"] == -1.0, "a colour that cannot be measured is said in the material"
