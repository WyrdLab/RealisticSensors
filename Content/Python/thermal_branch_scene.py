r"""thermal_branch_scene.py — the scene tool of branch mode, first form (EThermalSourceMode::Branch).

Branch mode swaps no material: each scene material carries a switch and a thermal side, which the thermal camera turns
on in its own view. This tool puts them into the materials a map uses. Per map it:

  1. walks every mesh component of every actor (the landscape left out: it draws its own thermal material) and
     collects each slot's material and the base material under it;
  2. COPIES a base material that the project cannot edit (an engine or another plugin's material: its path is not
     under /Game/) into `copy_folder`, and points every slot of this map that used it at the copy. An instance of
     such a material is refused (not built yet);
  3. EDITS each base material: adds a scalar parameter ThermalColumn, MF_ThermalSide, and MF_SensorSwitch between the
     material's own BaseColor, Metallic, Specular, Roughness and Emissive and its pins (an unconnected pin gets the
     engine's default as a constant: BaseColor 0, Metallic 0, Specular 0.5, Roughness 0.5, Emissive 0). A material
     already edited is left as it is but for its column. Refused, with the reason: a material that is not a surface
     material, that is not opaque or masked, that uses material attributes, or that has no editor graph;
  4. sets each material's column from the library's material-to-type bindings, the way the sensor reads them (column
     0 = no type, 1 + i = library type i; on an instance, as the instance's own parameter value);
  5. sets the usage flags each edited material needs for the components that draw it;
  6. backs up every file it is about to save (`backup_dir`, the project-relative path kept), then saves;
  7. reports: edited / refused and why / unedited, per material, into `<out>/scene_result.json`.

The thermal side's assets are made by thermal_branch_build.py; with "build": true the tool runs it first.

Config: `<out>/scene_config.json`:
    {"maps": ["/Game/Stages/S00_Static/S00_Static", ...], "copy_folder": "/Game/Stages/Materials/SensorSwitch",
     "library": "/Game/.../DA_Library" or null, "backup_dir": "D:/.../backup", "build": true, "dry_run": false}
Output directory: $RS_BRANCH_OUT, else the project's Saved/thermal_branch. The editor exits 0 whatever happens: read
the result file.

DEBT: materials that use material attributes, translucent materials, the landscape, instances of a material the
project cannot edit, and packed level instances are refused or left out, not edited. The proper version edits each of them.
"""

import json
import os
import shutil
import traceback

import unreal

import thermal_branch_build as build_mod

OUT_DIR = build_mod.OUT_DIR
COLUMN_PARAM = "ThermalColumn"   # Thermal/ThermalBranchTable.h, ColumnParameterName
MARK = "RS sensor switch:"      # the Desc of every node this tool adds: how an edited material is recognised

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
MP = unreal.MaterialProperty

# (material pin, MF_SensorSwitch input and output, the engine's value for an unconnected pin)
PINS = (
    (MP.MP_BASE_COLOR, "BaseColor", (0.0, 0.0, 0.0)),
    (MP.MP_METALLIC, "Metallic", 0.0),
    (MP.MP_SPECULAR, "Specular", 0.5),
    (MP.MP_ROUGHNESS, "Roughness", 0.5),
    (MP.MP_EMISSIVE_COLOR, "Emissive", (0.0, 0.0, 0.0)),
)

LOG = []


def log(msg):
    LOG.append(str(msg))
    unreal.log("[BRANCH-SCENE] " + str(msg))


def path_of(obj):
    return obj.get_path_name().split(".")[0] if obj is not None else None


def is_editable(path):
    return path.startswith("/Game/")


def mesh_components(world):
    out = []
    for actor in unreal.GameplayStatics.get_all_actors_of_class(world, unreal.Actor):
        for comp in actor.get_components_by_class(unreal.MeshComponent):
            if "Landscape" in comp.get_class().get_name():
                continue
            # An editor-only component (a camera's proxy mesh) is never in a game's picture: not edited.
            if comp.get_editor_property("is_editor_only") or actor.get_editor_property("is_editor_only_actor"):
                continue
            out.append((actor, comp))
    return out


def usage_needed(comp):
    """The usage flag a component type needs on its material (MaterialUsage name), or None."""
    cls = comp.get_class().get_name()
    if "InstancedStaticMesh" in cls or "HierarchicalInstanced" in cls or "FoliageInstanced" in cls:
        return "used_with_instanced_static_meshes"
    if "SplineMesh" in cls:
        return "used_with_spline_meshes"
    if isinstance(comp, unreal.SkinnedMeshComponent):
        return "used_with_skeletal_mesh"
    return None


def refusal(mat):
    """Why this base material cannot be edited, or None."""
    try:
        if mat.get_editor_property("material_domain") != unreal.MaterialDomain.MD_SURFACE:
            return "not a surface material"
        if mat.get_editor_property("blend_mode") not in (unreal.BlendMode.BLEND_OPAQUE, unreal.BlendMode.BLEND_MASKED):
            return "not opaque or masked (translucent materials are a later stage)"
        if mat.get_editor_property("use_material_attributes"):
            return "uses material attributes (a later stage)"
    except Exception as e:  # noqa: BLE001
        return "unreadable: %r" % e
    if MEL.get_num_material_expressions(mat) is None:
        return "no editor graph"
    return None


def is_edited(mat):
    for e in MEL.get_material_expressions(mat):
        try:
            if str(e.get_editor_property("desc")).startswith(MARK):
                return True
        except Exception:  # noqa: BLE001
            pass
    return False


def expr(mat, cls, x, y, desc):
    e = MEL.create_material_expression(mat, cls, x, y)
    if e is None:
        raise RuntimeError("could not create %s" % cls)
    e.set_editor_property("desc", MARK + " " + desc)
    return e


def wire(src, dst, pin, out=""):
    if not MEL.connect_material_expressions(src, out, dst, pin):
        raise RuntimeError("could not connect %s.%s -> %s.%s" % (src.get_name(), out, dst.get_name(), pin))


def edit(mat, column):
    """Put the switch and the thermal side into one base material. Returns the nodes added."""
    x0 = -1600
    col = expr(mat, unreal.MaterialExpressionScalarParameter, x0, -1200, "the material's thermal column")
    col.set_editor_property("parameter_name", COLUMN_PARAM)
    col.set_editor_property("default_value", float(column))
    side = expr(mat, unreal.MaterialExpressionMaterialFunctionCall, x0 + 300, -1200, "MF_ThermalSide")
    side.set_editor_property("material_function", EAL.load_asset(build_mod.P_SIDE))
    MEL.update_material_function(side.get_editor_property("material_function"))
    wire(col, side, "Column")
    sw = expr(mat, unreal.MaterialExpressionMaterialFunctionCall, x0 + 700, -1200, "MF_SensorSwitch")
    sw.set_editor_property("material_function", EAL.load_asset(build_mod.P_SWITCH))
    wire(side, sw, "Flag", "Flag")
    wire(side, sw, "SensorEmissive", "Emissive")
    added = 3
    for k, (prop, name, default) in enumerate(PINS):
        src = MEL.get_material_property_input_node(mat, prop)
        if src is not None:
            out = MEL.get_material_property_input_node_output_name(mat, prop) or ""
            wire(src, sw, "Own" + name, out)
        else:
            y = -1000 + 100 * k
            if isinstance(default, tuple):
                c = expr(mat, unreal.MaterialExpressionConstant3Vector, x0 + 300, y, "unconnected " + name)
                c.set_editor_property("constant", unreal.LinearColor(default[0], default[1], default[2], 1.0))
            else:
                c = expr(mat, unreal.MaterialExpressionConstant, x0 + 300, y, "unconnected " + name)
                c.set_editor_property("r", float(default))
            wire(c, sw, "Own" + name)
            added += 1
        if not MEL.connect_material_property(sw, name, prop):
            raise RuntimeError("could not connect MF_SensorSwitch.%s to the material's pin" % name)
    return added


def check_edit(mat):
    """Raise unless the edit is whole: every input of both calls wired, every switched pin fed by the switch. A call
    whose function was rebuilt with new input or output nodes loses its wires silently, and the material still
    compiles (seen 2026-12-14)."""
    calls = {}
    for e in MEL.get_material_expressions(mat):
        if isinstance(e, unreal.MaterialExpressionMaterialFunctionCall):
            f = e.get_editor_property("material_function")
            if f is not None and path_of(f) in (build_mod.P_SIDE, build_mod.P_SWITCH):
                calls.setdefault(path_of(f), []).append(e)
    if sorted(calls) != sorted((build_mod.P_SIDE, build_mod.P_SWITCH)) or any(len(v) != 1 for v in calls.values()):
        raise RuntimeError("%s: want one call of each function, found %r" %
                           (path_of(mat), {k: len(v) for k, v in calls.items()}))
    for f, (call,) in calls.items():
        names = [str(n) for n in MEL.get_material_expression_input_names(call)]
        peers = list(MEL.get_inputs_for_material_expression(mat, call))
        loose = [n for n, peer in zip(names, peers) if peer is None]
        if loose:
            raise RuntimeError("%s: %s inputs not wired: %s" % (path_of(mat), f.rsplit("/", 1)[1], loose))
    sw = calls[build_mod.P_SWITCH][0]
    for prop, name, _ in PINS:
        if MEL.get_material_property_input_node(mat, prop) != sw:
            raise RuntimeError("%s: pin %s is not fed by MF_SensorSwitch" % (path_of(mat), name))


def set_column(mat_or_inst, column):
    if isinstance(mat_or_inst, unreal.MaterialInstanceConstant):
        MEL.set_material_instance_scalar_parameter_value(mat_or_inst, COLUMN_PARAM, float(column))
        return
    for e in MEL.get_material_expressions(mat_or_inst):
        if isinstance(e, unreal.MaterialExpressionScalarParameter) and \
                str(e.get_editor_property("parameter_name")) == COLUMN_PARAM:
            if e.get_editor_property("default_value") != float(column):
                e.set_editor_property("default_value", float(column))
            return
    raise RuntimeError("%s has no %s parameter" % (path_of(mat_or_inst), COLUMN_PARAM))


def library_columns(library_path):
    """material path -> column, from the library's bindings (the sensor's reverse map, ThermalBranchTable.h)."""
    if not library_path:
        return {}
    lib = EAL.load_asset(library_path)
    types = [str(t.get_editor_property("type_name")) for t in lib.get_editor_property("types")]
    out = {}
    for b in lib.get_editor_property("material_bindings"):
        t = str(b.get_editor_property("type_name"))
        m = b.get_editor_property("material")
        m = m.load_synchronous() if hasattr(m, "load_synchronous") else m
        if m is not None and t in types:
            out[path_of(m)] = 1 + types.index(t)
    return out


def disk_file(package_name):
    """The file a package is saved to, or None (a new package)."""
    if not package_name.startswith("/Game/"):
        return None
    rel = package_name[len("/Game/"):]
    content = unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_content_dir())
    for ext in (".uasset", ".umap"):
        f = os.path.join(content, rel + ext)
        if os.path.isfile(f):
            return f
    return None


def backup_and_save(backup_dir, report):
    dirty = [p.get_name() for p in unreal.EditorLoadingAndSavingUtils.get_dirty_map_packages()]
    dirty += [p.get_name() for p in unreal.EditorLoadingAndSavingUtils.get_dirty_content_packages()]
    project = unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_dir())
    for name in dirty:
        f = disk_file(name)
        if f is None:
            report["new_files"].append(name)
            continue
        dst = os.path.join(backup_dir, os.path.relpath(f, project))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(f, dst)
        report["backed_up"].append(os.path.relpath(f, project).replace("\\", "/"))
    ok = unreal.EditorLoadingAndSavingUtils.save_dirty_packages(True, True)
    report["saved"] = bool(ok)
    report["saved_packages"] = dirty


def run_map(map_path, cfg, columns, report):
    les = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
    if not les.load_level(map_path):
        raise RuntimeError("could not load " + map_path)
    world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
    mats = report["materials"]
    copies = {}    # engine base material path -> its copy
    users = {}     # base material path -> [(actor, comp, slot, slot material)]
    for actor, comp in mesh_components(world):
        for i in range(comp.get_num_materials()):
            slot = comp.get_material(i)
            if slot is None:
                continue
            base = slot.get_base_material()
            users.setdefault(path_of(base), []).append((actor, comp, i, slot))

    report["components"][map_path] = sorted({"%s.%s" % (a.get_name(), c.get_name()) for a, c, _, _ in
                                             [u for us in users.values() for u in us]})
    for base_path, uses in sorted(users.items()):
        entry = mats.setdefault(base_path, {"maps": [], "slots": 0})
        entry["maps"].append(map_path)
        entry["slots"] += len(uses)
        base = EAL.load_asset(base_path)
        why = refusal(base)
        if why:
            entry.update(state="refused", why=why)
            continue
        target_path = base_path
        if not is_editable(base_path):
            if any(not isinstance(s, unreal.Material) for _, _, _, s in uses):
                entry.update(state="refused", why="an instance of a material the project cannot edit (a later stage)")
                continue
            target_path = cfg["copy_folder"] + "/" + base_path.rsplit("/", 1)[1]
            if not EAL.does_asset_exist(target_path):
                if cfg.get("dry_run"):
                    entry.update(state="would copy", copy=target_path)
                    continue
                if EAL.duplicate_asset(base_path, target_path) is None:
                    entry.update(state="refused", why="could not copy to " + target_path)
                    continue
            copies[base_path] = target_path
            entry["copy"] = target_path
        target = EAL.load_asset(target_path)
        column = columns.get(target_path, columns.get(base_path, 0))
        if cfg.get("dry_run"):
            entry.update(state="would edit", column=column)
            continue
        if is_edited(target):
            set_column(target, column)
            entry.update(column=column)
            entry.setdefault("state", "edited before")   # edited by this run for an earlier map keeps "edited"
        else:
            entry.update(state="edited", column=column, nodes_added=edit(target, column))
        check_edit(target)
        for flag in sorted({usage_needed(c) for _, c, _, _ in uses} - {None}):
            if not target.get_editor_property(flag):
                target.set_editor_property(flag, True)
                entry.setdefault("usage_set", []).append(flag)
        errs = [str(e) for e in (MEL.recompile_material(target) or [])]
        entry["compile_errors"] = errs
        if errs:
            raise RuntimeError("%s does not compile: %s" % (target_path, errs))
        st = MEL.get_statistics(target)
        entry["pixel_instructions"] = st.get_editor_property("num_pixel_shader_instructions")
        entry["samplers"] = st.get_editor_property("num_samplers")
        # Instances bound to a type of their own carry their column as an override.
        for _, _, _, slot in uses:
            sp = path_of(slot)
            if isinstance(slot, unreal.MaterialInstanceConstant) and sp in columns:
                set_column(slot, columns[sp])
        # Point this map's slots at the copy.
        if base_path in copies:
            copy = EAL.load_asset(copies[base_path])
            for actor, comp, i, _ in uses:
                actor.modify()
                comp.modify()
                comp.set_material(i, copy)
            entry["repointed_slots"] = entry.get("repointed_slots", 0) + len(uses)
    if not cfg.get("dry_run"):
        backup_and_save(cfg["backup_dir"], report)


def run(cfg):
    report = {"maps": cfg["maps"], "materials": {}, "components": {}, "backed_up": [], "new_files": []}
    if cfg.get("build"):
        report["build"] = build_mod.build()
    columns = library_columns(cfg.get("library"))
    report["library_columns"] = columns
    for m in cfg["maps"]:
        run_map(m, cfg, columns, report)
    report["summary"] = {s: sorted(p for p, e in report["materials"].items() if e.get("state") == s)
                         for s in sorted({e.get("state") for e in report["materials"].values()})}
    for p, e in sorted(report["materials"].items()):
        log("%-60s %s%s" % (p, e.get("state"), (" (%s)" % e["why"]) if "why" in e else ""))
    return report


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    result = {}
    try:
        with open(os.path.join(OUT_DIR, "scene_config.json"), "r", encoding="utf-8") as fh:
            cfg = json.load(fh)
        result.update(run(cfg))
        result["status"] = "ok"
    except Exception:  # noqa: BLE001 - reported in the result file
        result.update(status="error", traceback=traceback.format_exc())
        unreal.log_error("[BRANCH-SCENE] FAILED:\n" + result["traceback"])
    result["log"] = LOG + build_mod.LOG
    with open(os.path.join(OUT_DIR, "scene_result.json"), "w", encoding="utf-8") as fh:
        json.dump(result, fh, indent=2, default=str)
    unreal.log("[BRANCH-SCENE] DONE status=%s" % result["status"])
    unreal.SystemLibrary.quit_editor()


if __name__ == "__main__":
    main()
