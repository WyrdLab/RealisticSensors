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
    def __init__(self, path, parent=None):
        super().__init__(path)
        self.parent = parent if parent is not None else _Material("/Game/M_Base")

    def get_base_material(self):
        return self.parent.get_base_material()

    def get_editor_property(self, name):
        return {"parent": self.parent}[name]


class _Mesh:
    pass


@pytest.fixture
def tool(tmp_path, monkeypatch):
    unreal = mock.MagicMock()
    unreal.Material, unreal.MaterialInstanceConstant = _Material, _Instance
    unreal.MaterialInstance = _Instance
    unreal.MeshComponent = _Mesh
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

    def edit_base(target, column, entry, drawn, places, usage, report):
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
    assert unreal.RsThermalBranchPinLibrary.collect_garbage_now.call_count >= 3, "garbage collected between materials"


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
    unreal.RsThermalBranchPinLibrary.set_instance_scalar.side_effect = \
        lambda i, n, v: stored.__setitem__(i.path, v)
    answer = unreal.RsColourMeasure
    measured = {"/Game/Paint": (answer.MEASURED, 0.41237, "", ""), "/Game/Car": (answer.MEASURED, 0.2, "tried: 0.02", ""),
                "/Game/Moss": (answer.NOT_MEASURABLE, -1.0, "", "it reads the scene's depth")}
    asked = {}

    def mean_own_colour(inst, components, slots):
        asked[inst.path] = list(zip(components, slots))
        return measured[inst.path]

    unreal.RsThermalBranchPinLibrary.mean_own_colour.side_effect = mean_own_colour
    paint, car, moss, engine = (_Instance(p) for p in ("/Game/Paint", "/Game/Car", "/Game/Moss", "/Engine/Fixed"))

    wall, body, land = _Mesh(), _Mesh(), object()
    uses = [(paint, wall, 0), (car, body, 2), (moss, None, 0), (engine, wall, 1), (paint, body, 1), (paint, land, 0)]
    first, changed = scene.new_report(), []
    scene.measure_instances(uses, first, changed)
    assert asked == {"/Game/Paint": [(wall, 0), (body, 1)], "/Game/Car": [(body, 2)], "/Game/Moss": []}, \
        "each once, on every mesh that draws it (a terrain's component is none)"
    assert [p.get_name() for p in changed] == ["/Game/Car", "/Game/Paint"]
    assert stored == {"/Game/Paint": 0.4124, "/Game/Car": 0.2}
    assert sorted(first["colour_measured"]) == ["/Game/Paint"]
    assert first["colour_assumed"] == {"/Game/Car": [0.2, "tried: 0.02"]}, "what was averaged or tried is listed apart"
    assert sorted(first["colour_unmeasured"]) == ["/Engine/Fixed", "/Game/Moss"]

    scene.DECIDED.clear()   # as a new run does
    second, changed = scene.new_report(), []
    measured["/Game/Paint"] = (answer.MEASURED, 0.414, "", "")   # another run's bake: within the step
    scene.measure_instances(uses, second, changed)
    assert changed == [] and stored["/Game/Paint"] == 0.4124, "a second run changes nothing"

    scene.DECIDED.clear()
    third, changed = scene.new_report(), []
    for path in measured:
        measured[path] = (answer.FAILED, -1.0, "", "this editor draws nothing")
    scene.measure_instances([u for u in uses if u[0] is not engine], third, changed)
    assert changed == [] and stored == {"/Game/Paint": 0.4124, "/Game/Car": 0.2}, "a failed measuring keeps the values"
    assert sorted(third["colour_failed"]) == ["/Game/Car", "/Game/Moss", "/Game/Paint"] and not third["colour_unmeasured"]

    scene.DECIDED.clear()
    measured["/Game/Paint"] = (answer.NOT_MEASURABLE, -1.0, "", "it reads the scene's depth now")
    scene.measure_instances([(paint, wall, 0)], scene.new_report(), changed)
    assert stored["/Game/Paint"] == -1.0, "a colour that cannot be measured is said in the material"


def test_a_child_that_reads_its_parents_old_value_keeps_it_when_the_parent_gets_a_new_one(tool):
    scene, unreal = tool.scene, tool.unreal
    parent = _Instance("/Game/Z_Parent")   # after its children in the order of the paths
    same, child = _Instance("/Game/C_Same", parent), _Instance("/Game/B_Child", parent)
    grandchild = _Instance("/Game/A_Grandchild", child)
    named = {i.path: i for i in (parent, same, child, grandchild)}
    unreal.EditorAssetLibrary.load_asset.side_effect = lambda p: named[p]
    stored = {"/Game/M_Base": 0.5}

    def read(inst, _name):
        return stored[inst.path] if inst.path in stored else read(inst.parent, _name)

    unreal.MaterialEditingLibrary.get_material_instance_scalar_parameter_value.side_effect = read
    unreal.RsThermalBranchPinLibrary.set_instance_scalar.side_effect = \
        lambda i, n, v: stored.__setitem__(i.path, v)
    measured = {"/Game/Z_Parent": 0.2, "/Game/C_Same": 0.2, "/Game/B_Child": 0.5, "/Game/A_Grandchild": 0.5}
    unreal.RsThermalBranchPinLibrary.mean_own_colour.side_effect = \
        lambda inst, *_: (unreal.RsColourMeasure.MEASURED, measured[inst.path], "", "")

    changed = []
    scene.measure_instances([(i, None, 0) for i in named.values()], scene.new_report(), changed)
    assert {p: read(i, "") for p, i in named.items()} == measured, "each reads its own mean"
    assert sorted(stored) == ["/Game/B_Child", "/Game/M_Base", "/Game/Z_Parent"], "a value of its own only where it differs"
    assert [p.get_name() for p in changed] == ["/Game/Z_Parent", "/Game/B_Child"]
    scene.DECIDED.clear()
    changed.clear()
    scene.measure_instances([(i, None, 0) for i in named.values()], scene.new_report(), changed)
    assert changed == [], "a second run changes nothing"

    # The parent met first in a later map: the child decided before it is looked at again. The same for the columns.
    scene.DECIDED.clear()
    del stored["/Game/Z_Parent"], stored["/Game/B_Child"]
    scene.write_instances({child.path: (child, 0.5)}, "ThermalColumn", changed)
    assert changed == []
    scene.write_instances({parent.path: (parent, 0.2)}, "ThermalColumn", changed)
    assert (read(parent, ""), read(child, "")) == (0.2, 0.5)


def test_a_material_edited_before_gets_its_roughness_wire_once_and_nothing_else(tool, monkeypatch):
    scene, unreal = tool.scene, tool.unreal
    mat = _Material("/Game/Paint")
    wired = []
    unreal.RsThermalBranchPinLibrary.wire_own_roughness_to_side.side_effect = \
        lambda m: (wired.append(m.path), ("", len(wired) == 1))[1]
    for name, value in (("is_edited", True), ("set_scalar", False), ("add_missing_pins", []), ("add_missing_colour", []),
                        ("switch_source", None), ("restore_typed_values", []),
                        ("clear_constant_pins", []), ("nearest_surface_settings", []), ("is_thin_glass", False),
                        ("check_edit", None), ("check_instances", 9), ("measure_colour", None)):
        monkeypatch.setattr(scene, name, lambda *a, value=value: value)

    first, second = {}, {}
    assert scene.edit_base(mat, 3, first, [], [], [], scene.new_report())
    assert first["roughness_added"] is True and "colour_added" not in first and "pins_added" not in first
    assert not scene.edit_base(mat, 3, second, [], [], [], scene.new_report()), "a second run changes nothing"
    assert "roughness_added" not in second

    unreal.RsThermalBranchPinLibrary.wire_own_roughness_to_side.side_effect = lambda m: ("no input", False)
    with pytest.raises(RuntimeError, match="roughness cannot be wired"):
        scene.edit_base(mat, 3, {}, [], [], [], scene.new_report())


def test_a_material_past_the_texture_limit_is_refused_by_its_count(tool):
    """Its own compile says so, or that of the instance whose switches turn the most textures on."""
    scene, unreal = tool.scene, tool.unreal
    said = "error: Shader is using too many SRVs: 66 (only 64 supported)"
    assert "binds 66 textures" in scene.compile_failure(_Material("/Game/Wall"), [said])
    assert "a shader takes 64" in scene.compile_failure(_Material("/Game/Wall"), [said])

    base = _Material("/Game/Wall")
    plain, most = _Instance("/Game/Plain", base), _Instance("/Game/Damaged", base)
    library = unreal.RsThermalBranchPinLibrary
    library.num_textures_bound.side_effect = lambda m: {"/Game/Wall": 40, "/Game/Plain": 40, "/Game/Damaged": 66}[m.path]
    library.compile_errors_when_compiled.return_value = []
    assert scene.check_instances(base, [plain, most]) == 66, "one that compiles is let through"
    library.compile_errors_when_compiled.assert_called_once_with(most)
    library.compile_errors_when_compiled.return_value = [said]
    with pytest.raises(RuntimeError, match="/Game/Damaged binds 66 textures"):
        scene.check_instances(base, [plain, most])


class _Node:
    def __init__(self, **properties):
        self.properties, self.inputs = properties, {}

    def get_editor_property(self, name):
        return self.properties.get(name, "")

    def set_editor_property(self, name, value):
        self.properties[name] = value


def test_a_value_typed_on_a_pin_goes_through_the_switch_and_is_put_back_where_it_was_lost(tool, monkeypatch):
    scene, unreal = tool.scene, tool.unreal
    mp = scene.MP
    typed = {mp.MP_ROUGHNESS: types.SimpleNamespace(r=0.1),
             mp.MP_BASE_COLOR: types.SimpleNamespace(r=0.2, g=0.4, b=0.6)}
    unreal.RsThermalBranchPinLibrary.typed_pin_value.side_effect = lambda mat, prop: typed.get(prop)
    unreal.LinearColor.side_effect = lambda *rgba: rgba
    switch = _Node()
    monkeypatch.setattr(scene.MEL, "get_material_property_input_node", lambda mat, prop: None)
    monkeypatch.setattr(scene.MEL, "create_material_expression", lambda *a: _Node())
    monkeypatch.setattr(scene.MEL, "connect_material_expressions",
                        lambda src, out, dst, pin: dst.inputs.__setitem__(pin, src) or True)
    mat = _Material("/Game/Paint")
    for k, (prop, name, default) in enumerate(scene.PINS):
        scene.wire_pin(mat, switch, None, k, prop, name, default, 0)
    got = {pin: node.properties for pin, node in switch.inputs.items()}
    assert got["OwnRoughness"]["r"] == 0.1 and got["OwnBaseColor"]["constant"][:3] == (0.2, 0.4, 0.6)
    assert got["OwnSpecular"]["r"] == 0.5 and got["OwnMetallic"]["r"] == 0.0, "nobody typed there: the engine's default"

    # As an earlier version of the tool left it: the default stands where a value was typed.
    monkeypatch.setattr(scene, "switch_source", lambda mat, pin: switch.inputs.get(pin))
    got["OwnRoughness"].update(r=0.5, desc=got["OwnSpecular"]["desc"].replace("Specular", "Roughness"))
    assert scene.restore_typed_values(mat) == ["Roughness"], "that one alone"
    assert got["OwnRoughness"]["r"] == 0.1
    assert scene.restore_typed_values(mat) == [], "a second run changes nothing"


def test_a_material_with_nothing_on_its_roughness_pin_mirrors_nothing(tool, monkeypatch):
    """The switch hands on the engine's 0.5 for such a pin; the thermal side gets -1, once, and never that 0.5."""
    scene, unreal = tool.scene, tool.unreal

    default, own = _Node(desc="RS sensor switch: unconnected Roughness", r=0.5), _Node(desc="", r=0.1)
    switch, side = _Node(), _Node()
    scene.build_mod.P_SWITCH, scene.build_mod.P_SIDE = "switch", "side"
    monkeypatch.setattr(scene, "function_call", lambda mat, path: {"switch": switch, "side": side}[path])
    monkeypatch.setattr(scene.MEL, "get_material_expression_input_names", lambda node: ["Other", "OwnRoughness"])
    monkeypatch.setattr(scene.MEL, "get_inputs_for_material_expression", lambda mat, node: [None, node.inputs.get("OwnRoughness")])
    monkeypatch.setattr(scene.MEL, "create_material_expression", lambda *a: _Node())
    monkeypatch.setattr(scene.MEL, "connect_material_expressions",
                        lambda src, out, dst, pin: dst.inputs.__setitem__(pin, src) or True)
    copied = unreal.RsThermalBranchPinLibrary.wire_own_roughness_to_side
    copied.return_value = ("", True)

    switch.inputs["OwnRoughness"] = default
    assert scene.wire_own_roughness(_Material("/Game/Plain")) is True
    assert side.inputs["OwnRoughness"].properties["r"] == -1.0 and not copied.called
    assert scene.wire_own_roughness(_Material("/Game/Plain")) is False, "a second run changes nothing"

    switch.inputs["OwnRoughness"] = own
    assert scene.wire_own_roughness(_Material("/Game/Paint")) is True
    assert copied.called, "a roughness somebody gave is wired as it is"
