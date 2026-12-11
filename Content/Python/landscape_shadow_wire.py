r"""landscape_shadow_wire.py — the DEFAULT landscape material samples the cast-shadow map.

`M_ThermalLandscape` is the permanent thermal material every stage's landscape carries
unless it brings its own (S14, S07, and the auto-realism baseline). It called
`MF_ThermalEnvT` with `GainScale` left at its 1.0 default, so its `ShadowVis` was the
constant 1: with the sensor's `bThermalUsesSunShadowDepthMap` ON, the terrain rendered
FULLY LIT while `Land_PatternMean` carried the shadowed mean, and the whole plane sat
`Land_SolarGain_C * f_shadowed * mean_lit` ABOVE its level. Measured on S14: one value
across 174 037 plane pixels under a 24 m wall.

`M_ThermalPass`, the S09 stage's landscape material (the testbed's content since its plan 2.2c)
and the M1 map's own `M_Landscape` all already sample it; this script gives the default landscape the same wiring:

    MF_SunShadowVis  ->  MF_ThermalEnvT.GainScale  ->  MF_ThermalCore.ShadowVis

DELIBERATELY NOT COPIED from the S09 builder: S09 multiplies `GainScale` by
`region_alpha / REF_ALPHA` as well. That alpha ratio rides the same input as the shadow
factor, which is a hack — a solar-gain scale and a shadow mask sharing one pin. The
default landscape has one material and no regions, so `GainScale` is the shadow factor and
nothing else.

FLAG-OFF RUNS STAY BIT-IDENTICAL. `MF_SunShadowVis` returns 1.0 when the MPC's
`SunShadow_Enabled` is 0, which is what `RenderSunShadowDepthForView` leaves it at for a
sensor that does not render the map (and at night). `GainScale = 1` is the pin's own
default, so nothing about S07 or the default S14 run changes.

IDEMPOTENCE: every node this script creates carries a `Desc` beginning with `LSW:`. On
rerun it deletes every `LSW:`-marked node in the asset first, then rebuilds — deleting the
source leaves `GainScale` unconnected, i.e. exactly the pre-run graph. Proof: run twice and
diff `<out>/M_ThermalLandscape.nodes.txt` (the dump excludes object names, GUIDs and editor
XY, which are not part of the graph's meaning). Task 9's nodes (written once by a
script since deleted) carry a `T9:` marker, which this script deliberately does not reuse: a
rerun of this script must not delete them.

Modes (from `<out>/config.json` {"mode": "probe"|"run", "out_dir": ...}, default "run"):
  probe  READ-ONLY. Dumps the graph and reports which wiring branch `run` would take.
  run    Wires, recompiles, and saves ONLY `M_ThermalLandscape`.

Output directory: $RS_LSW_OUT, else "out_dir" from the config file, else the project's Saved/lsw.

Run headless (one UE at a time):

    UnrealEditor.exe <uproject> -stdout -fullstdoutlogoutput -unattended -nosplash \
        -RenderOffscreen -NoLiveCoding -log=LSW.log \
        '-ExecCmds=py D:\...\Content\Python\landscape_shadow_wire.py'
"""

import json
import os
import traceback

import unreal

# ---------------------------------------------------------------------------
# Constants
# ---------------------------------------------------------------------------

DEFAULT_OUT_DIR = os.path.join(unreal.Paths.project_saved_dir(), "lsw")   # no machine path (testbed plan 2.3 step 4)
OUT_DIR = os.environ.get("RS_LSW_OUT") or DEFAULT_OUT_DIR
CFG_PATH = os.path.join(OUT_DIR, "config.json")
RESULT_PATH = os.path.join(OUT_DIR, "result.json")

LSW = "LSW:"  # the Desc marker that makes this script idempotent

PKG_MAT = "/RealisticSensors/Materials"
PKG_MF = PKG_MAT + "/MaterialFunctions"

P_LAND = PKG_MAT + "/M_ThermalLandscape"
P_ENVT = PKG_MF + "/MF_ThermalEnvT"
P_SHADOW = PKG_MF + "/MF_SunShadowVis"
P_THERMALIZE = PKG_MF + "/MF_Thermalize"

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary

LOG = []


def log(msg):
    line = str(msg)
    LOG.append(line)
    unreal.log("[LSW] " + line)


def warn(msg):
    line = "WARN " + str(msg)
    LOG.append(line)
    unreal.log_warning("[LSW] " + line)


# ---------------------------------------------------------------------------
# Graph helpers. This script only ever edits a MATERIAL (never a function), so the
# MaterialFunction variants are not needed here.
# ---------------------------------------------------------------------------


def load(path):
    asset = EAL.load_asset(path)
    if asset is None:
        raise RuntimeError("could not load asset %r" % path)
    return asset


def cls_name(expr):
    return expr.get_class().get_name() if expr is not None else "None"


def prop(expr, name):
    """get_editor_property, None if the property does not exist on this class."""
    try:
        return expr.get_editor_property(name)
    except Exception:
        return None


def asset_path_of(obj):
    if obj is None:
        return None
    try:
        return str(obj.get_path_name()).split(".")[0]
    except Exception:
        return str(obj)


def inputs_list(mat, expr):
    """[(input_name, connected_expression_or_None), ...] in pin order."""
    names = [str(n) for n in MEL.get_material_expression_input_names(expr)]
    vals = list(MEL.get_inputs_for_material_expression(mat, expr))
    return [(n, vals[i] if i < len(vals) else None) for i, n in enumerate(names)]


def inputs_map(mat, expr):
    return dict(inputs_list(mat, expr))


def new_expr(mat, expr_class, x, y, desc):
    e = MEL.create_material_expression(mat, expr_class, x, y)
    if e is None:
        raise RuntimeError("create_material_expression failed for %s" % expr_class)
    e.set_editor_property("desc", LSW + desc)
    return e


def connect(frm, from_out, to, to_in):
    ok = MEL.connect_material_expressions(frm, from_out, to, to_in)
    if not ok:
        raise RuntimeError("connect failed: %s['%s'] -> %s['%s']"
                           % (cls_name(frm), from_out, cls_name(to), to_in))
    return ok


def func_calls(mat, fn_path):
    """Every MaterialFunctionCall in `mat` that calls the function at `fn_path`."""
    out = []
    for e in MEL.get_material_expressions(mat):
        if cls_name(e) != "MaterialExpressionMaterialFunctionCall":
            continue
        if asset_path_of(prop(e, "material_function")) == fn_path:
            out.append(e)
    return out


# ---------------------------------------------------------------------------
# Node dump — stable across runs (no object names, no GUIDs, no editor XY), so two
# runs' dumps diff byte-identical iff the graph's MEANING is unchanged.
# ---------------------------------------------------------------------------

_DUMP_PROPS = (
    "desc",
    "parameter_name",
    "default_value",
    "group",
    "const_a",
    "const_b",
    "description",
    "input_name",
    "output_name",
    "sort_priority",
)


def _fmt(name, v):
    if v is None:
        return None
    if isinstance(v, (bool, int, float, str)):
        return v
    if isinstance(v, unreal.Name):
        return str(v)
    return None


def short_id(expr):
    """A stable, name-free identifier for a node (used to describe connections)."""
    if expr is None:
        return "-"
    bits = [cls_name(expr)]
    for p in ("desc", "parameter_name", "input_name", "output_name"):
        v = _fmt(p, prop(expr, p))
        if v not in (None, ""):
            bits.append("%s=%s" % (p, v))
    fn = prop(expr, "material_function")
    if fn is not None:
        bits.append("fn=%s" % asset_path_of(fn))
    coll = prop(expr, "collection")
    if coll is not None:
        bits.append("coll=%s" % asset_path_of(coll))
    return "<" + " ".join(str(b) for b in bits) + ">"


def describe(mat, expr):
    bits = [cls_name(expr)]
    for p in _DUMP_PROPS:
        v = _fmt(p, prop(expr, p))
        if v is None or v == "":
            continue
        bits.append("%s=%s" % (p, v))
    fn = prop(expr, "material_function")
    if fn is not None:
        bits.append("material_function=%s" % asset_path_of(fn))
    coll = prop(expr, "collection")
    if coll is not None:
        bits.append("collection=%s" % asset_path_of(coll))
    conns = []
    for name, peer in inputs_list(mat, expr):
        if peer is None:
            continue
        out_name = ""
        try:
            res = MEL.get_input_node_output_name_for_material_expression(expr, peer)
            out_name = res[1] if isinstance(res, tuple) else str(res)
        except Exception:
            pass
        conns.append("%s<-%s%s" % (name, short_id(peer), (":" + str(out_name)) if out_name else ""))
    if conns:
        bits.append("in{%s}" % ", ".join(sorted(conns)))
    return " | ".join(str(b) for b in bits)


def dump_nodes(mat, label):
    lines = sorted(describe(mat, e) for e in MEL.get_material_expressions(mat))
    path = os.path.join(OUT_DIR, "%s.nodes.txt" % label)
    with open(path, "w", encoding="utf-8") as fh:
        fh.write("# %s — %d nodes\n" % (label, len(lines)))
        fh.write("\n".join(lines))
        fh.write("\n")
    log("dump %s: %d nodes -> %s" % (label, len(lines), path))
    return path, len(lines)


def delete_lsw_nodes(mat, label):
    """Delete every node whose Desc starts with the LSW: marker. Idempotence step 1.

    Deleting the MF_SunShadowVis call leaves MF_ThermalEnvT's GainScale UNCONNECTED,
    which is the pre-run graph exactly — the pin's own 1.0 default is what the material
    read before this script existed.
    """
    doomed = [e for e in MEL.get_material_expressions(mat)
              if str(prop(e, "desc") or "").startswith(LSW)]
    for e in doomed:
        MEL.delete_material_expression(mat, e)
    log("%s: deleted %d pre-existing LSW: node(s)" % (label, len(doomed)))
    return len(doomed)


# ---------------------------------------------------------------------------
# Survey — which branch the wiring takes, and why. Shared by probe and run so the
# read-only mode reports the same decision the writing mode acts on.
# ---------------------------------------------------------------------------


def survey(mat):
    envt = func_calls(mat, P_ENVT)
    thz = func_calls(mat, P_THERMALIZE)
    shadow = func_calls(mat, P_SHADOW)
    out = {
        "envt_calls": len(envt),
        "thermalize_calls": len(thz),
        "sun_shadow_vis_calls": len(shadow),
        "nodes": len(list(MEL.get_material_expressions(mat))),
    }
    if envt:
        gs = inputs_map(mat, envt[0]).get("GainScale")
        out["envt_input_names"] = [n for n, _ in inputs_list(mat, envt[0])]
        out["gain_scale_connected_to"] = short_id(gs) if gs is not None else None
        out["branch"] = "wire-existing-envt" if len(envt) == 1 else "AMBIGUOUS-multiple-envt"
    else:
        out["branch"] = "insert-envt-into-thermalize" if len(thz) == 1 else "BLOCKED-no-envt-no-thermalize"
        if thz:
            tin = inputs_map(mat, thz[0])
            out["thermalize_input_names"] = [n for n, _ in inputs_list(mat, thz[0])]
            out["thermalize_T_C_connected_to"] = (
                short_id(tin["T_C"]) if tin.get("T_C") is not None else None)
    log("survey: %s" % json.dumps(out, default=str))
    return out


# ---------------------------------------------------------------------------
# The wiring
# ---------------------------------------------------------------------------


def wire(mat, sv):
    """Feed a fresh MF_SunShadowVis call into the landscape's MF_ThermalEnvT GainScale.

    Two branches, because whether the material calls MF_ThermalEnvT explicitly is a fact
    about the asset and not one this script may assume. `MF_Thermalize`'s blank `T_C`
    resolves through its PREVIEW pin to an INTERNAL MF_ThermalEnvT call whose GainScale is
    hardwired to 1.0 and unreachable from outside — so if the material
    leans on that default, the only way to modulate the solar gain is to place its OWN
    MF_ThermalEnvT and drive T_C explicitly. That substitution is exactly equivalent at
    GainScale = 1, which is what keeps every flag-OFF run bit-identical.
    """
    branch = sv["branch"]
    if branch.startswith("AMBIGUOUS") or branch.startswith("BLOCKED"):
        raise RuntimeError(
            "cannot wire %s: %s (envt_calls=%d thermalize_calls=%d). The graph is not the "
            "one this script was written against; open it before changing this code."
            % (P_LAND, branch, sv["envt_calls"], sv["thermalize_calls"]))

    shadow_fn = load(P_SHADOW)
    vis = new_expr(mat, unreal.MaterialExpressionMaterialFunctionCall, -700, 700,
                   "MF_SunShadowVis — per-pixel cast-shadow visibility, 1 = lit")
    vis.set_editor_property("material_function", shadow_fn)
    added = ["MaterialFunctionCall MF_SunShadowVis"]

    if branch == "wire-existing-envt":
        envt = func_calls(mat, P_ENVT)[0]
        prior = inputs_map(mat, envt).get("GainScale")
        if prior is not None:
            # Nothing in the default landscape should be driving this pin. If something
            # is, stop rather than silently discard whatever it was.
            raise RuntimeError(
                "MF_ThermalEnvT.GainScale is already driven by %s in %s — this script would "
                "overwrite it. Decide what the two factors mean together before rerunning."
                % (short_id(prior), P_LAND))
        connect(vis, "", envt, "GainScale")
        added.append("MF_SunShadowVis -> MF_ThermalEnvT.GainScale")
    else:
        thz = func_calls(mat, P_THERMALIZE)[0]
        prior_tc = inputs_map(mat, thz).get("T_C")
        if prior_tc is not None:
            raise RuntimeError(
                "MF_Thermalize.T_C is already driven by %s in %s, so the material does NOT "
                "rely on the preview default and this branch is wrong for it."
                % (short_id(prior_tc), P_LAND))
        envt_fn = load(P_ENVT)
        envt = new_expr(mat, unreal.MaterialExpressionMaterialFunctionCall, -400, 700,
                        "MF_ThermalEnvT — the landscape T_C, made reachable so GainScale "
                        "can carry the shadow factor (the preview default's copy is not)")
        envt.set_editor_property("material_function", envt_fn)
        connect(vis, "", envt, "GainScale")
        connect(envt, "", thz, "T_C")
        added += ["MaterialFunctionCall MF_ThermalEnvT",
                  "MF_SunShadowVis -> MF_ThermalEnvT.GainScale",
                  "MF_ThermalEnvT -> MF_Thermalize.T_C"]

    log("wired (%s): %s" % (branch, added))
    return {"branch": branch, "added": added}


def run(mode):
    mat = load(P_LAND)
    n_before = len(list(MEL.get_material_expressions(mat)))
    out = {"asset": P_LAND, "nodes_before": n_before, "mode": mode}

    if mode == "probe":
        out["survey"] = survey(mat)
        out["dump"], out["nodes_after"] = dump_nodes(mat, "M_ThermalLandscape.probe")
        # The EQUIVALENCE the insert branch rests on, read rather than assumed: a fresh
        # MF_ThermalEnvT call reproduces MF_Thermalize's preview default only if GainScale
        # is its ONLY input (anything else the preview drives would be lost). Both function
        # graphs are dumped so the claim is checkable off the artifact.
        envt = load(P_ENVT)
        thz = load(P_THERMALIZE)
        for fn, label in ((envt, "MF_ThermalEnvT.probe"), (thz, "MF_Thermalize.probe")):
            lines = sorted(
                "%s | input_name=%s | desc=%s"
                % (cls_name(e), _fmt("input_name", prop(e, "input_name")),
                   _fmt("desc", prop(e, "desc")))
                for e in MEL.get_material_function_expressions(fn)
                if cls_name(e) == "MaterialExpressionFunctionInput")
            p = os.path.join(OUT_DIR, "%s.inputs.txt" % label)
            with open(p, "w", encoding="utf-8") as fh:
                fh.write("\n".join(lines) + "\n")
            out.setdefault("function_inputs", {})[label] = lines
            log("%s FunctionInputs: %s" % (label, lines))
        out["all_checks_pass"] = True
        return out

    out["lsw_nodes_deleted_on_entry"] = delete_lsw_nodes(mat, "M_ThermalLandscape")
    sv = survey(mat)
    out["survey"] = sv
    out.update(wire(mat, sv))

    errs = [str(e) for e in MEL.recompile_material(mat)]
    out["compile_errors"] = errs
    log("recompile %s: %s" % (P_LAND, errs if errs else "OK"))

    # ONLY this asset. Nothing else in the graph was touched, and a blanket save would
    # commit whatever else the editor happened to dirty on load.
    saved = EAL.save_asset(P_LAND, only_if_is_dirty=False)
    out["saved"] = bool(saved)
    log("saved %s: %s" % (P_LAND, saved))

    out["nodes_after"] = len(list(MEL.get_material_expressions(mat)))
    out["dump"], _ = dump_nodes(mat, "M_ThermalLandscape")

    # The one thing that must be true afterwards, asserted rather than assumed: the
    # material now REACHES MF_SunShadowVis. A wiring that silently no-opped would leave
    # this at 0 and the whole S14 shadow referee would fail for an invisible reason.
    reached = len(func_calls(mat, P_SHADOW))
    out["sun_shadow_vis_calls_after"] = reached
    out["all_checks_pass"] = bool(reached == 1 and not errs and saved)
    log("M_ThermalLandscape: %d -> %d nodes; MF_SunShadowVis calls=%d"
        % (n_before, out["nodes_after"], reached))
    return out


def main():
    global OUT_DIR, RESULT_PATH        # must precede every use of these names (Py3.12)
    try:
        os.makedirs(OUT_DIR, exist_ok=True)
    except Exception:
        pass
    mode = "run"
    try:
        if os.path.isfile(CFG_PATH):
            with open(CFG_PATH, "r", encoding="utf-8") as fh:
                cfg = json.load(fh)
            mode = cfg.get("mode", "run")
            if cfg.get("out_dir"):
                OUT_DIR = cfg["out_dir"]
                RESULT_PATH = os.path.join(OUT_DIR, "result.json")
                os.makedirs(OUT_DIR, exist_ok=True)
    except Exception as exc:
        warn("could not read %s (%s) — defaulting to mode 'run'" % (CFG_PATH, exc))

    log("landscape_shadow_wire.py starting, mode=%r, out=%r" % (mode, OUT_DIR))
    result = {"mode": mode, "status": "unknown"}
    try:
        result.update(run(mode))
        result["status"] = "ok"
    except Exception:
        result["status"] = "error"
        result["all_checks_pass"] = False
        result["traceback"] = traceback.format_exc()
        unreal.log_error("[LSW] FAILED:\n" + result["traceback"])

    result["log"] = LOG
    try:
        with open(RESULT_PATH, "w", encoding="utf-8") as fh:
            json.dump(result, fh, indent=2, default=str)
        log("wrote %s" % RESULT_PATH)
    except Exception as exc:
        unreal.log_error("[LSW] could not write %s: %s" % (RESULT_PATH, exc))

    unreal.log("[LSW] DONE status=%s pass=%s" % (result["status"], result.get("all_checks_pass")))
    unreal.SystemLibrary.quit_editor()


main()
