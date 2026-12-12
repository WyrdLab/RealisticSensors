r"""thermal_encode_sign.py — MF_ThermalEncode keeps the sign of a temperature below 0 C.

The thermal pass carries a pixel's temperature in its emissive colour, and the engine cuts that colour at 0
(MaterialTemplate.ush, GetMaterialEmissive): in material mode every surface below 0 C read exactly 0. The encoding that
carries the sign, and why it is that one, is stated at the decode: Public/Thermal/ThermalPixelDecode.h.

`MF_ThermalEncode` is the one place the layout is written: M_ThermalPass calls it, and so does MF_Thermalize, through
which M_ThermalLandscape and the testbed's M_ThermalLandscape_S09 render. Its graph was

    saturate(Eps), T_C, saturate(SkyView)  ->  Make Vector3  ->  Result

and this script puts one Custom node before the result:

    saturate(Eps), T_C, saturate(SkyView)  ->  Make Vector3  ->  Custom: RsThermalEncodePixel  ->  Result
                                                                 (Shaders/Private/ThermalPixelEncode.ush)

The material-id pass is not touched: M_ThermalPass replaces this function's result by the id, after it.

IDEMPOTENCE: the node carries the Desc marker `TES:`. A rerun finds it and writes it again from this file. No node is ever
deleted: the plugin loads this function while the engine starts, which roots its nodes, and deleting a rooted node stops
the editor ("Assertion failed: !IsRooted()"). Proof: run twice and diff `<out>/MF_ThermalEncode.nodes.txt`.

Modes (from `<out>/config.json` {"mode": "probe"|"run"}, default "run"):
  probe  READ-ONLY. Dumps the graph.
  run    Dumps the graph (`.before`), wires it, recompiles every loaded material that calls the function, saves ONLY
         MF_ThermalEncode, and dumps the graph again.

Output directory: $RS_TES_OUT, else the project's Saved/tes.

Run headless (one UE at a time), and read `<out>/result.json`: the editor exits 0 whatever happens.

    UnrealEditor.exe <uproject> -stdout -fullstdoutlogoutput -unattended -nosplash \
        -RenderOffscreen -NoLiveCoding -log=TES.log \
        '-ExecCmds=py D:\...\Content\Python\thermal_encode_sign.py'
"""

import json
import os
import traceback

import unreal

OUT_DIR = os.environ.get("RS_TES_OUT") or os.path.join(unreal.Paths.project_saved_dir(), "tes")
CFG_PATH = os.path.join(OUT_DIR, "config.json")
RESULT_PATH = os.path.join(OUT_DIR, "result.json")

TES = "TES:"  # the Desc marker that makes this script idempotent

PKG_MAT = "/RealisticSensors/Materials"
P_ENCODE = PKG_MAT + "/MaterialFunctions/MF_ThermalEncode"
CALLERS = (PKG_MAT + "/M_ThermalPass", PKG_MAT + "/M_ThermalLandscape")   # compiled here as the check of the edit

INCLUDE = "/RealisticSensors/Private/ThermalPixelEncode.ush"
PIN = "EpsTSky"                      # the Custom node's one input: "Make Vector3" of the three inputs below
CODE = "return RsThermalEncodePixel(%s.x, %s.y, %s.z);" % (PIN, PIN, PIN)
INPUTS = ("Eps", "T_C", "SkyView")   # the function's inputs, in the order "Make Vector3" packs them

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary

LOG = []


def log(msg):
    LOG.append(str(msg))
    unreal.log("[TES] " + str(msg))


def load(path):
    asset = EAL.load_asset(path)
    if asset is None:
        raise RuntimeError("could not load asset %r" % path)
    return asset


def cls_name(expr):
    return expr.get_class().get_name().replace("MaterialExpression", "") if expr is not None else "None"


def prop(expr, name):
    """get_editor_property, None if the property does not exist on this class."""
    try:
        return expr.get_editor_property(name)
    except Exception:
        return None


def connect(frm, to, to_in):
    if not MEL.connect_material_expressions(frm, "", to, to_in):
        raise RuntimeError("connect failed: %s -> %s['%s']" % (cls_name(frm), cls_name(to), to_in))


def short_id(expr):
    """A name-free identifier for a node (used to describe connections)."""
    bits = [cls_name(expr)]
    for p in ("desc", "input_name", "output_name"):
        v = prop(expr, p)
        if v is not None and str(v) not in ("", "None"):
            bits.append("%s=%s" % (p, v))
    return "<" + " ".join(bits) + ">"


def dump_nodes(fn, label):
    """One line a node, sorted: no object names, GUIDs or editor XY, so two dumps are equal iff the graphs mean the same."""
    lines = []
    for e in MEL.get_material_function_expressions(fn):
        bits = [short_id(e)]
        for p in ("code", "include_file_paths"):
            v = prop(e, p)
            if v is not None:
                bits.append("%s=%s" % (p, [str(x) for x in v] if p == "include_file_paths" else v))
        names = [str(n) for n in MEL.get_material_expression_input_names(e)]
        peers = list(MEL.get_inputs_for_material_function_expression(fn, e))
        bits += ["in%d %s<-%s" % (i, names[i], short_id(p)) for i, p in enumerate(peers) if p is not None]
        lines.append(" | ".join(bits))
    path = os.path.join(OUT_DIR, "%s.nodes.txt" % label)
    with open(path, "w", encoding="utf-8") as fh:
        fh.write("\n".join(sorted(lines)) + "\n")
    log("dump %s: %d nodes -> %s" % (label, len(lines), path))
    return lines


def one(nodes, cls, **props):
    """The one node of class `cls` whose properties read `props`, or a refusal: the graph is not the one expected."""
    hits = [e for e in nodes if cls_name(e) == cls and all(str(prop(e, k)) == v for k, v in props.items())]
    if len(hits) != 1:
        raise RuntimeError("%d nodes of class %s %s in %s, want 1: the graph is not the one this script was written "
                           "against; open it before changing this code" % (len(hits), cls, props, P_ENCODE))
    return hits[0]


def wire(fn):
    nodes = list(MEL.get_material_function_expressions(fn))
    result = one(nodes, "FunctionOutput")
    pack = one(nodes, "Convert")
    # The node packs (saturate(Eps), T_C, saturate(SkyView)), or the code below would read the wrong channels.
    peers = list(MEL.get_inputs_for_material_function_expression(fn, pack))
    for peer, name, saturated in zip(peers, INPUTS, (True, False, True)):
        if saturated:
            if cls_name(peer) != "Saturate":
                raise RuntimeError("%s is not saturated before it is packed" % name)
            peer = list(MEL.get_inputs_for_material_function_expression(fn, peer))[0]
        if peer != one(nodes, "FunctionInput", input_name=name):
            raise RuntimeError("Make Vector3 reads %s where %s is expected" % (short_id(peer), name))

    mine = [e for e in nodes if str(prop(e, "desc") or "").startswith(TES)]
    if len(mine) > 1:
        raise RuntimeError("%d nodes marked %s, want at most 1" % (len(mine), TES))
    node = mine[0] if mine else MEL.create_material_expression_in_function(fn, unreal.MaterialExpressionCustom, -200, 0)
    node.set_editor_property("desc", TES + "the pass layout; keeps the sign of T_C (ThermalPixelDecode.h)")
    node.set_editor_property("description", "RsThermalEncodePixel")
    node.set_editor_property("output_type", unreal.CustomMaterialOutputType.CMOT_FLOAT3)
    node.set_editor_property("code", CODE)
    node.set_editor_property("include_file_paths", [INCLUDE])
    pin = unreal.CustomInput()
    pin.set_editor_property("input_name", PIN)
    node.set_editor_property("inputs", [pin])
    connect(pack, node, PIN)
    connect(node, result, "")
    log("%s: %s" % ("rewritten" if mine else "added", short_id(node)))


def run(mode):
    fn = load(P_ENCODE)
    if mode == "probe":
        return {"nodes": dump_nodes(fn, "MF_ThermalEncode.probe"), "all_checks_pass": True}
    out = {"nodes_before": dump_nodes(fn, "MF_ThermalEncode.before")}
    callers = [load(p) for p in CALLERS]
    wire(fn)
    MEL.update_material_function(fn)
    out["compile_errors"] = {p: [str(e) for e in MEL.recompile_material(m)] for p, m in zip(CALLERS, callers)}
    out["nodes_after"] = dump_nodes(fn, "MF_ThermalEncode")
    if any(out["compile_errors"].values()):
        raise RuntimeError("not saved, compile errors: %s" % out["compile_errors"])
    # ONLY this asset: its callers hold no copy of the graph.
    out["saved"] = bool(EAL.save_asset(P_ENCODE, only_if_is_dirty=False))
    out["all_checks_pass"] = out["saved"]
    return out


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    mode = "run"
    if os.path.isfile(CFG_PATH):
        with open(CFG_PATH, "r", encoding="utf-8") as fh:
            mode = json.load(fh).get("mode", "run")
    log("thermal_encode_sign.py starting, mode=%r, out=%r" % (mode, OUT_DIR))
    result = {"mode": mode}
    try:
        result.update(run(mode))
        result["status"] = "ok"
    except Exception:
        result.update(status="error", all_checks_pass=False, traceback=traceback.format_exc())
        unreal.log_error("[TES] FAILED:\n" + result["traceback"])
    result["log"] = LOG
    with open(RESULT_PATH, "w", encoding="utf-8") as fh:
        json.dump(result, fh, indent=2, default=str)
    unreal.log("[TES] DONE status=%s pass=%s" % (result["status"], result["all_checks_pass"]))
    unreal.SystemLibrary.quit_editor()


main()
