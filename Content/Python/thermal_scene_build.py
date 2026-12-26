r"""thermal_scene_build.py — builds the plugin assets of the thermal camera's material mode (EThermalSourceMode::Material).

Material mode swaps no material. A scene material carries a switch and a thermal side, and the thermal camera turns the
switch on for its own view with one bit of the view's post-process user flags. This script makes the seven plugin assets
that needs (the scene tool, thermal_scene_prepare.py, puts them into a project's materials):

  /RealisticSensors/Rendering/RT_ThermalBranchIndex   R32F, 64 x 4096: cell (column, row) = a line of the values
  /RealisticSensors/Rendering/RT_ThermalBranchValues  RGBA32F, 136 x 4096: line 0 = the scene line, then value sets
      (8 texels of scalars, then 2 x 64 of heat sources)
      Layout: Source/RealisticSensors/Public/Thermal/ThermalBranchTable.h. The sensor writes both whole before its
      captures; the size here must be that header's (the sensor refuses any other, and logs why).
  /RealisticSensors/Rendering/RT_SunShadowHistory     R32F: the past sun shadow maps of shadow memory (RS ADR-0059), in
      squares of 1024 texels, 4 x 3. Saved at one texel a square; it takes its full size (48 MB) while a sensor has shadow
      memory on (Control/ThermalShadowHistory.h).
  /RealisticSensors/Rendering/RT_ThermalPictures      R8, 2048 x 2048 with mips: the pictures of an object's warm spots, 64
      tiles of 256 texels (Thermal/ThermalPictures.h). The sensor draws a picture into it when a spot first needs it.
  /RealisticSensors/Materials/MaterialFunctions/MF_ThermalSide
      in:  Column (scalar; the material's ThermalColumn parameter)
      out: Flag (1 in a view whose user flags carry the bit, else 0), Emissive (the thermal pixel where Flag is 1,
           else 0)
      The object's heat-pattern texture is a texture parameter of the function, ThermalDataTex, read at the mesh's UV
      0 by a sample node of its own, as M_ThermalPass reads it, through the view's shared sampler (no sampler slot of
      the material's own): the engine's default texture until an object's private copy of its material sets its own
      (the sensor makes that copy once, for an object with such a texture).
      One Custom node, so the branch is a real one: the legacy material translator turns an If node into a lerp, and
      both sides would then run in every view. The pixel is M_ThermalPass's, node for node, from
      Shaders/Private/ThermalSide.ush. The object's row is custom primitive data slot RowSlot (a ScalarParameter
      'ThermalRow' with custom primitive data on), the view bit ViewUserFlagBit: both read from the project's
      URsThermalBranchSettings when this script runs, so a change of either needs a rerun.
  /RealisticSensors/Materials/MaterialFunctions/MF_SensorSwitch
      in:  Flag, and the material's own BaseColor, Metallic, Specular, Roughness, Emissive, Opacity, plus SensorEmissive
      out: BaseColor, Metallic, Specular, Roughness, Emissive, Opacity: the own value where Flag is 0 (passed through,
           untouched), the sensor's look where it is 1 (BaseColor 0, Metallic 0, Specular 0, Roughness 1, Emissive =
           SensorEmissive: with lighting off the engine draws BaseColor plus Emissive, so the pixel is the emissive
           alone; Opacity 1: a see-through material draws solid, its pixel unmixed with what is behind it, as glass is
           to a thermal camera).
      It names no sensor: any sensor that draws through emissive can sit behind it.
  /RealisticSensors/Materials/MaterialFunctions/MF_ThermalScene
      out: one per value of MPC_ThermalScene that a landscape's thermal look reads (SCENE_READS): the collection's
           value in a view without the bit, as before; in the thermal view the table's scene line (texels 0 to 10,
           Thermal/ThermalBranchTable.h, PackSceneLine: the sun, its shadow and the terrain), and ThermalPassActive is
           1 there. So the landscape's thermal
           look is on in the thermal view, behind the same bit, with values the sensor writes into the table, not the
           collection. MF_Thermalize and MF_ThermalEnvT (the plugin's landscape functions) read these values through it
           (route_scene_reads, run here on both); a project's landscape material reads its own through it once the
           scene tool has routed it.

IDEMPOTENCE: each asset is made when missing and rebuilt in place when present (its nodes cleared and made again), so
the materials that call the functions keep their references. Proof: run twice and compare `<out>/*.nodes.txt`.

Output directory: $RS_THERMAL_SCENE_OUT, else the project's Saved/thermal_scene. Read `<out>/build_result.json`: the editor
exits 0 whatever happens. Run headless (one UE at a time):

    UnrealEditor.exe <uproject> -stdout -unattended -nosplash -RenderOffscreen -NoLiveCoding -log=ThermalSceneBuild.log \
        '-ExecCmds=py D:\...\Content\Python\thermal_scene_build.py'

or import it and call build() from another editor script (thermal_scene_prepare.py does, with "build": true).
"""

import json
import os
import traceback

import unreal

OUT_DIR = os.environ.get("RS_THERMAL_SCENE_OUT") or os.path.join(unreal.Paths.project_saved_dir(), "thermal_scene")

P_RENDER = "/RealisticSensors/Rendering"
P_FUNCS = "/RealisticSensors/Materials/MaterialFunctions"
P_INDEX = P_RENDER + "/RT_ThermalBranchIndex"
P_VALUES = P_RENDER + "/RT_ThermalBranchValues"
P_SHADOW = P_RENDER + "/RT_SunShadowDepth"
P_HISTORY = P_RENDER + "/RT_SunShadowHistory"
P_PICTURES = P_RENDER + "/RT_ThermalPictures"
DEFAULT_TEXTURE = "/Engine/EngineResources/DefaultTexture"   # M_ThermalPass's ThermalDataTex default
P_SIDE = P_FUNCS + "/MF_ThermalSide"
P_SWITCH = P_FUNCS + "/MF_SensorSwitch"
P_SCENE = P_FUNCS + "/MF_ThermalScene"
P_MPC = "/RealisticSensors/Materials/MPC_ThermalScene"
# The plugin's functions a landscape's thermal look calls: their reads of SCENE_READS go through MF_ThermalScene.
# MF_ThermalCore (the sun's direction) and MF_SunShadowVis (the sun's shadow) are called by M_ThermalPass too, where the
# view has no bit and MF_ThermalScene returns the collection's value as it came.
LANDSCAPE_FUNCTIONS = (P_FUNCS + "/MF_Thermalize", P_FUNCS + "/MF_ThermalEnvT", P_FUNCS + "/MF_ThermalCore",
                       P_FUNCS + "/MF_SunShadowVis")

# (MPC_ThermalScene parameter = MF_ThermalScene output, its HLSL in the thermal view). NOTE: the texels are
# PackSceneLine's (Thermal/ThermalBranchTable.h), line 0; a vector parameter keeps (x, y) and has z, w at 0, as the
# sensor pushes it to the collection in material mode.
SCENE_READS = (
    ("ThermalPassActive", "1.0"),
    # NOTE: texel 0's w is the sun's visibility, not the collection's w of Sun_Direction_Toward (1 with a directional
    # sun, 0 without, when xyz is 0 too): it is rebuilt from xyz, a unit vector or none.
    ("Sun_Direction_Toward", "float4(ValuesTex.Load(int3(0, 0, 0)).xyz, "
                             "dot(ValuesTex.Load(int3(0, 0, 0)).xyz, ValuesTex.Load(int3(0, 0, 0)).xyz) > 0.25 ? 1.0 : 0.0)"),
    ("Sun_Visibility", "ValuesTex.Load(int3(0, 0, 0)).w"),
    ("SunShadow_Enabled", "ValuesTex.Load(int3(1, 0, 0)).x"),
    ("SunShadow_Center", "ValuesTex.Load(int3(2, 0, 0))"),
    ("SunShadow_Right", "ValuesTex.Load(int3(3, 0, 0))"),
    ("SunShadow_Up", "ValuesTex.Load(int3(4, 0, 0))"),
    ("SunShadow_Forward", "ValuesTex.Load(int3(5, 0, 0))"),
    ("SunShadow_Params", "ValuesTex.Load(int3(6, 0, 0))"),
    ("SunShadow_Bias", "ValuesTex.Load(int3(7, 0, 0))"),
    ("Land_BaseT_C", "ValuesTex.Load(int3(8, 0, 0)).x"),
    ("Land_SolarGain_C", "ValuesTex.Load(int3(8, 0, 0)).y"),
    ("Land_SkyView", "ValuesTex.Load(int3(8, 0, 0)).z"),
    ("Land_PatternMean", "ValuesTex.Load(int3(8, 0, 0)).w"),
    ("Land_EnvFieldMin", "float4(ValuesTex.Load(int3(9, 0, 0)).xy, 0.0, 0.0)"),
    ("Land_EnvFieldSize", "float4(ValuesTex.Load(int3(9, 0, 0)).zw, 0.0, 0.0)"),
    ("Land_EnvFieldActive", "ValuesTex.Load(int3(10, 0, 0)).x"),
)
SCENE_VECTORS = ("Land_EnvFieldMin", "Land_EnvFieldSize", "Sun_Direction_Toward", "SunShadow_Center", "SunShadow_Right",
                 "SunShadow_Up", "SunShadow_Forward", "SunShadow_Params", "SunShadow_Bias")
# A material's pins a read could feed directly (route_scene_reads).
MATERIAL_PINS = ("MP_BASE_COLOR", "MP_METALLIC", "MP_SPECULAR", "MP_ROUGHNESS", "MP_ANISOTROPY", "MP_EMISSIVE_COLOR",
                 "MP_OPACITY", "MP_OPACITY_MASK", "MP_NORMAL", "MP_TANGENT", "MP_WORLD_POSITION_OFFSET",
                 "MP_SUBSURFACE_COLOR", "MP_AMBIENT_OCCLUSION", "MP_REFRACTION", "MP_PIXEL_DEPTH_OFFSET",
                 "MP_SHADING_MODEL", "MP_MATERIAL_ATTRIBUTES", "MP_CUSTOM_DATA0", "MP_CUSTOM_DATA1")

# NOTE: Thermal/ThermalBranchTable.h's IndexColumns, LineTexels and TableRows. The sensor checks the sizes it loads.
INDEX_SIZE = (64, 4096)
VALUES_SIZE = (136, 4096)
HISTORY_SIZE = (4, 3)   # URsThermalShadowHistory's TilesX, TilesY
PICTURES_SIZE = (2048, 2048)   # Thermal/ThermalPictures.h's SheetTexels

INCLUDE = "/RealisticSensors/Private/ThermalSide.ush"
# A see-through surface draws in the translucency pass, which keeps no depth between its surfaces: two see-through
# surfaces over one pixel (a car's windscreen and its rear window, seen from the side) land in draw order, not nearest
# first. So in the thermal view a see-through pixel that lies behind the custom depth at its place is dropped, and only
# the nearest see-through surface stays, a two-sided one seen from either side (a camera inside a car sees its glass
# from behind; a one-sided material's back faces the engine never draws, in any view). The
# custom depth holds it because a see-through material the scene tool edited writes custom depth where its opacity is 1
# (its opacity mask clip value is 1: that is the thermal view alone, where the switch gives Opacity 1; elsewhere its own
# opacity, below 1, writes none), and the sensor switches custom depth on for the component while it is in the world.
# The custom depth's other surfaces (labelled opaque meshes) are hidden by the scene depth already where they are
# nearer. Read in the base pass only (the custom depth pass runs this material too, and must write every surface).
# NOTE: device depth is reversed (nearer is larger); a surface farther than the custom depth by more than a ten-
# thousandth of its distance is dropped.
# A see-through surface's colour leaves the base pass multiplied by its fog transmittance (BasePassPixelShader.usf:
# Color * Fogging.a + Fogging.rgb, with "Apply Fogging" on). The thermal view has fog off, so the factor is 1 to float
# rounding only, interpolated per vertex in a perspective view, and the half-float target then took a value a hair
# under its step one or two steps lower: S15's pane read 0.125 C (2 steps) low on every perspective pixel and exact on
# the orthographic camera, and exact with the pane's fogging switched off. So a see-through pixel leaves scaled up by
# 2^-14, far below any half-float step (2^-11 relative at most) and far above that rounding: a value already within
# 2^-14 of the next step up reads one step high, the worst error this adds. Every channel is scaled alike: the sky
# view's +2 for a temperature below 0 C keeps its place (S15's pane read -10 and -0.3 C exactly with it). An alpha
# composite (premultiplied) material takes both guards: the engine compiles it with MATERIALBLENDING_TRANSLUCENT set
# beside MATERIALBLENDING_ALPHACOMPOSITE (MaterialShared.cpp, the blend mode defines), and fogs it the same way.
# How wide a pixel is at the surface, for the mip a warm spot's picture is read at: from the view's scale and the distance along
# it (an orthographic view has one width everywhere). Not by ddx: the read lies inside branches and loops, where a derivative
# is undefined, and Nanite's base pass is a compute shader, which has none of its own.
SIDE_CODE = ("[branch] if (Flag > 0.5)\n"
             "{\n"
             "#if defined(IS_BASE_PASS) && MATERIALBLENDING_TRANSLUCENT\n"
             "    float RsNearestZ = SceneTexturesStruct.CustomDepthTexture.Load(int3(Parameters.SvPosition.xy, 0)).r;\n"
             "    clip(Parameters.SvPosition.z - RsNearestZ * 0.9999);\n"
             "#endif\n"
             "    float RsAlong = ResolvedView.ViewToClip[3][3] < 1.0 ? GetScreenPosition(Parameters).w : 1.0;\n"
             "    float RsPixelCm = 2.0 * RsAlong / (abs(ResolvedView.ViewToClip[0][0]) * ResolvedView.ViewSizeAndInvSize.x);\n"
             "    float3 RsPixel = RsThermalSide(IndexTex, ValuesTex, ShadowTex, ShadowTexSampler, HistoryTex, Column, Row,\n"
             "                                   WorldPos, ShadowPos, ShadowNormal, Parameters.TwoSidedSign, TexR, OwnColour,\n"
             "                                   ColourMean, OwnRoughness, Parameters.CameraVector, PictureTex, RsPixelCm,\n"
             "                                   MeshUV, UVBeside, UVBelow);\n"
             "#if MATERIALBLENDING_TRANSLUCENT\n"
             "    RsPixel *= 1.00006103515625;\n"
             "#endif\n"
             "    return RsPixel;\n"
             "}\n"
             "return float3(0.0, 0.0, 0.0);")

MEL = unreal.MaterialEditingLibrary
EAL = unreal.EditorAssetLibrary
LOG = []


def log(msg):
    LOG.append(str(msg))
    unreal.log("[THERMAL-BUILD] " + str(msg))


def settings():
    """The project's thermal switch settings (URsThermalBranchSettings), read from its config."""
    cdo = unreal.get_default_object(unreal.RsThermalBranchSettings)
    return int(cdo.get_editor_property("row_slot")), int(cdo.get_editor_property("view_user_flag_bit"))


def make_or_load(path, cls, factory):
    if EAL.does_asset_exist(path):
        return EAL.load_asset(path), False
    folder, name = path.rsplit("/", 1)
    asset = unreal.AssetToolsHelpers.get_asset_tools().create_asset(name, folder, cls, factory)
    if asset is None:
        raise RuntimeError("could not create %s" % path)
    return asset, True


def make_table(path, fmt, size, mips=False):
    rt, made = make_or_load(path, unreal.TextureRenderTarget2D, unreal.TextureRenderTargetFactoryNew())
    rt.set_editor_property("render_target_format", fmt)
    rt.set_editor_property("filter", unreal.TextureFilter.TF_NEAREST)
    rt.set_editor_property("address_x", unreal.TextureAddress.TA_CLAMP)
    rt.set_editor_property("address_y", unreal.TextureAddress.TA_CLAMP)
    rt.set_editor_property("auto_generate_mips", mips)   # it then HAS mips; what fills them is the caller's own
    rt.set_editor_property("clear_color", unreal.LinearColor(0.0, 0.0, 0.0, 0.0))
    # NOTE: set_editor_property on the size runs PostEditChangeProperty, whose "larger than 2048?" question an
    # unattended editor answers No: the size is clamped to 2048. The resize sets it directly.
    unreal.RenderingLibrary.resize_render_target2d(rt, size[0], size[1])
    if not EAL.save_asset(path, only_if_is_dirty=False):
        raise RuntimeError("could not save %s" % path)
    got = (int(rt.get_editor_property("size_x")), int(rt.get_editor_property("size_y")))
    if got != tuple(size):
        raise RuntimeError("%s is %r, want %r" % (path, got, size))
    log("%s %s: %r %s" % ("made" if made else "rebuilt", path, got, fmt))
    return rt


def fn_expr(fn, cls, x, y):
    e = MEL.create_material_expression_in_function(fn, cls, x, y)
    if e is None:
        raise RuntimeError("could not create %s" % cls)
    return e


def wire(src, dst, pin, out=""):
    if not MEL.connect_material_expressions(src, out, dst, pin):
        raise RuntimeError("could not connect %s.%s -> %s.%s" % (src.get_name(), out, dst.get_name(), pin))


KEPT = {}   # function path -> {("in"|"out", name): the kept FunctionInput / FunctionOutput node}


def optional(fn_in, value):
    """A function input a caller may leave unwired: it then reads value (a scalar, or a colour's three numbers)."""
    v = value if isinstance(value, tuple) else (value, 0.0, 0.0)
    preview = unreal.Vector4f()   # its constructor takes no numbers
    for axis, number in zip("xyzw", v + (1.0,)):
        preview.set_editor_property(axis, number)
    fn_in.set_editor_property("preview_value", preview)
    fn_in.set_editor_property("use_preview_value_as_default", True)
    return fn_in


def fn_input(fn, name, kind, order, y):
    e = KEPT.get(fn.get_path_name(), {}).pop(("in", name), None) or \
        fn_expr(fn, unreal.MaterialExpressionFunctionInput, -1200, y)
    e.set_editor_property("input_name", name)
    e.set_editor_property("input_type", kind)
    e.set_editor_property("sort_priority", order)
    return e


def fn_output(fn, name, order, y):
    e = KEPT.get(fn.get_path_name(), {}).pop(("out", name), None) or \
        fn_expr(fn, unreal.MaterialExpressionFunctionOutput, 600, y)
    e.set_editor_property("output_name", name)
    e.set_editor_property("sort_priority", order)
    return e


def custom(fn, x, y, desc, code, out_type, pins, includes=()):
    c = fn_expr(fn, unreal.MaterialExpressionCustom, x, y)
    c.set_editor_property("description", desc)
    c.set_editor_property("code", code)
    c.set_editor_property("output_type", out_type)
    c.set_editor_property("include_file_paths", list(includes))
    ins = []
    for name in pins:
        p = unreal.CustomInput()
        p.set_editor_property("input_name", name)
        ins.append(p)
    c.set_editor_property("inputs", ins)
    return c


def texture_object(fn, tex, x, y):
    t = fn_expr(fn, unreal.MaterialExpressionTextureObject, x, y)
    t.set_editor_property("texture", tex)
    return t


def delete_node(fn, e):
    """Delete one node of a function."""
    # NOTE: not MEL.delete_material_expression_in_function: it asserts on a function the engine keeps rooted
    # (MF_ThermalCore and MF_SunShadowVis, called by the thermal pass material a class default object loads, and
    # MF_ThermalScene, which those two call).
    if not unreal.RsThermalBranchPinLibrary.delete_expression_in_function(fn, e):
        raise RuntimeError("could not delete a node from %s" % fn.get_path_name())


def is_pin_node(e):
    return isinstance(e, (unreal.MaterialExpressionFunctionInput, unreal.MaterialExpressionFunctionOutput))


def fresh_function(path, desc):
    """The function, made or emptied. A rebuild KEEPS its input and output nodes (fn_input / fn_output take them back by
    name): a material's call node is wired to them by their ids, and new ones drop every wire of every caller (seen
    2026-12-14: a rebuilt MF_ThermalSide left the edited material's switch input unconnected, the switch never on)."""
    fn, made = make_or_load(path, unreal.MaterialFunction, unreal.MaterialFunctionFactoryNew())
    kept = KEPT.setdefault(fn.get_path_name(), {})
    kept.clear()
    if not made:
        # NOTE: delete_all_material_expressions_in_function left about half the nodes in place (2026-12-14, a rerun of
        # this script: 24 nodes where 13 were built), so the nodes go one by one, until none is left.
        for _ in range(8):
            left = [e for e in MEL.get_material_function_expressions(fn) if not is_pin_node(e)]
            if not left:
                break
            for e in left:
                delete_node(fn, e)
        for e in MEL.get_material_function_expressions(fn):
            if not is_pin_node(e):
                raise RuntimeError("could not clear %s" % path)
            key = ("in", str(e.get_editor_property("input_name"))) if isinstance(
                e, unreal.MaterialExpressionFunctionInput) else ("out", str(e.get_editor_property("output_name")))
            if key in kept:   # a duplicate (an earlier broken build): goes
                delete_node(fn, e)
            else:
                kept[key] = e
    fn.set_editor_property("description", desc)
    fn.set_editor_property("expose_to_library", False)
    return fn


def drop_unused_pins(fn):
    """Delete the kept input and output nodes the build did not take back."""
    for e in KEPT.pop(fn.get_path_name(), {}).values():
        delete_node(fn, e)


def dump_nodes(fn, label):
    """One line a node, sorted, without object names: two dumps are equal iff the graphs mean the same."""
    lines = []
    for e in MEL.get_material_function_expressions(fn):
        bits = [e.get_class().get_name()]
        for p in ("input_name", "output_name", "description", "code", "parameter_name", "primitive_data_index",
                  "const_bit_index", "texture", "sampler_source", "use_preview_value_as_default"):
            try:
                v = e.get_editor_property(p)
            except Exception:  # noqa: BLE001 - the class has no such property
                continue
            bits.append("%s=%s" % (p, v.get_path_name() if hasattr(v, "get_path_name") else v))
        names = [str(n) for n in MEL.get_material_expression_input_names(e)]
        peers = list(MEL.get_inputs_for_material_function_expression(fn, e))
        bits += ["%s<-%s" % (names[i], p.get_class().get_name()) for i, p in enumerate(peers) if p is not None]
        lines.append(" | ".join(bits))
    path = os.path.join(OUT_DIR, "%s.nodes.txt" % label)
    with open(path, "w", encoding="utf-8") as fh:
        fh.write("\n".join(sorted(lines)) + "\n")
    return len(lines)


def build_thermal_side(index_rt, values_rt, history_rt, pictures_rt, row_slot, bit):
    fn = fresh_function(P_SIDE, "Material mode: the thermal side of a scene material. Built by "
                                "Content/Python/thermal_scene_build.py; do not edit by hand.")
    shadow = EAL.load_asset(P_SHADOW)
    if shadow is None:
        raise RuntimeError("missing " + P_SHADOW)
    column = fn_input(fn, "Column", unreal.FunctionInputType.FUNCTION_INPUT_SCALAR, 0, 0)
    # The material's own BaseColor and its mean luminance, for the sun each pixel takes up by its colour (RS ADR-0058).
    # Optional: a material edited before they were there leaves them unwired, reads below 0 and is drawn as it was. The
    # mean comes in as an input, not as a parameter of this function: a parameter inside a called function has one
    # default for every caller, and a base material must carry its own.
    colour = optional(fn_input(fn, "OwnBaseColor", unreal.FunctionInputType.FUNCTION_INPUT_VECTOR3, 1, 1200),
                      (-1.0, -1.0, -1.0))
    mean = optional(fn_input(fn, "ColourMean", unreal.FunctionInputType.FUNCTION_INPUT_SCALAR, 2, 1300), -1.0)
    # The material's own Roughness, for how far it mirrors (RS ADR-0060); unwired reads below 0: it mirrors nothing.
    # NOTE: the way to the camera is no input: Parameters.CameraVector in SIDE_CODE is the unit vector toward it, right
    # in an orthographic view too.
    roughness = optional(fn_input(fn, "OwnRoughness", unreal.FunctionInputType.FUNCTION_INPUT_SCALAR, 3, 1500), -1.0)
    row = fn_expr(fn, unreal.MaterialExpressionScalarParameter, -1200, 150)
    row.set_editor_property("parameter_name", "ThermalRow")
    row.set_editor_property("default_value", 0.0)
    row.set_editor_property("use_custom_primitive_data", True)
    row.set_editor_property("primitive_data_index", row_slot)
    flag = fn_expr(fn, unreal.MaterialExpressionPostVolumeUserFlagTest, -1200, 300)
    flag.set_editor_property("const_bit_index", bit)
    wp = fn_expr(fn, unreal.MaterialExpressionWorldPosition, -1200, 500)
    wp_rgb = fn_expr(fn, unreal.MaterialExpressionComponentMask, -1000, 500)   # as M_ThermalPass hands it on
    for ch in ("r", "g", "b"):
        wp_rgb.set_editor_property(ch, True)
    wp_rgb.set_editor_property("a", False)
    wire(wp, wp_rgb, "")
    vn = fn_expr(fn, unreal.MaterialExpressionVertexNormalWS, -1200, 600)
    t_index = texture_object(fn, index_rt, -1200, 700)
    t_values = texture_object(fn, values_rt, -1200, 800)
    t_shadow = texture_object(fn, shadow, -1200, 900)
    t_history = texture_object(fn, history_rt, -1200, 1400)
    t_pictures = texture_object(fn, pictures_rt, -1200, 1600)
    # The heat-pattern texture, as M_ThermalPass samples it (ThermalDataTex at UV 0, colour sampler); its R is the
    # texture's term. The sample sits outside the branch, so the engine takes its UV derivatives as for any sample.
    # Its sampler is the view's shared one (wrap, the world group's filter), not the texture's own: a sampler of its own
    # took one more of the 16 sampler slots of every edited material, in every view, and a scene material near the
    # limit then fails to compile and draws the engine's default material. The shared one takes no slot in a material
    # that already samples through it, one in a material that does not (measured 2026-12-15 on a copy of the engine's
    # BasicShapeMaterial with one texture: 2 slots before the edit, 4 after it with the texture's own sampler, 3 with
    # the shared one). The index and values tables and the picture sheet are read by Load and take none; the shadow table's own sampler is
    # the one slot the thermal side always adds.
    t_heat = fn_expr(fn, unreal.MaterialExpressionTextureObjectParameter, -1600, 1000)
    t_heat.set_editor_property("parameter_name", "ThermalDataTex")
    t_heat.set_editor_property("texture", EAL.load_asset(DEFAULT_TEXTURE))
    t_heat.set_editor_property("sampler_type", unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    uv0 = fn_expr(fn, unreal.MaterialExpressionTextureCoordinate, -1600, 1100)
    uv0.set_editor_property("coordinate_index", 0)
    t_sample = fn_expr(fn, unreal.MaterialExpressionTextureSample, -1200, 1000)
    t_sample.set_editor_property("sampler_type", unreal.MaterialSamplerType.SAMPLERTYPE_COLOR)
    t_sample.set_editor_property("sampler_source", unreal.SamplerSourceMode.SSM_WRAP_WORLD_GROUP_SETTINGS)
    wire(t_heat, t_sample, "Tex")
    wire(uv0, t_sample, "UVs")
    # The same UV, for a warm spot's picture that is laid on by it, and how far it moves from pixel to pixel, for its blur (RS
    # ADR-0062). By nodes, outside the branch: where a pixel shader's ddx is missing (Nanite's compute base pass) the engine
    # works a node's answer out by itself.
    beside = fn_expr(fn, unreal.MaterialExpressionDDX, -1200, 1700)
    below = fn_expr(fn, unreal.MaterialExpressionDDY, -1200, 1800)
    wire(uv0, beside, "")
    wire(uv0, below, "")
    # NOTE: no pixel normal: the sun and sky terms use the mesh's own normal (ShadowNormal), as material mode's pass
    # material sees it; the scene material's normal map would bend them (ThermalSide.ush).
    pins = ("Flag", "IndexTex", "ValuesTex", "ShadowTex", "HistoryTex", "Column", "Row", "WorldPos", "ShadowPos", "ShadowNormal",
            "TexR", "OwnColour", "ColourMean", "OwnRoughness", "PictureTex", "MeshUV", "UVBeside", "UVBelow")
    side = custom(fn, -400, 300, "RsThermalSide (thermal side)", SIDE_CODE,
                  unreal.CustomMaterialOutputType.CMOT_FLOAT3, pins, (INCLUDE,))
    for src, pin in ((flag, "Flag"), (t_index, "IndexTex"), (t_values, "ValuesTex"), (t_shadow, "ShadowTex"),
                     (t_history, "HistoryTex"), (column, "Column"), (row, "Row"), (wp_rgb, "WorldPos"), (wp, "ShadowPos"),
                     (vn, "ShadowNormal"), (colour, "OwnColour"), (mean, "ColourMean"),
                     (roughness, "OwnRoughness"), (t_pictures, "PictureTex"), (uv0, "MeshUV"), (beside, "UVBeside"),
                     (below, "UVBelow")):
        wire(src, side, pin)
    wire(t_sample, side, "TexR", "R")
    wire(flag, fn_output(fn, "Flag", 0, 0), "")
    wire(side, fn_output(fn, "Emissive", 1, 300), "")
    drop_unused_pins(fn)
    MEL.update_material_function(fn)
    if not EAL.save_asset(P_SIDE, only_if_is_dirty=False):
        raise RuntimeError("could not save " + P_SIDE)
    nodes = dump_nodes(fn, "MF_ThermalSide")
    if nodes != 22:
        raise RuntimeError("MF_ThermalSide has %d nodes, built 22" % nodes)
    log("MF_ThermalSide: %d nodes, row slot %d, bit %d" % (nodes, row_slot, bit))


# (output, own input, its type, the sensor's look as HLSL)
SWITCHED = (
    ("BaseColor", "OwnBaseColor", "v3", "float3(0.0, 0.0, 0.0)"),
    ("Metallic", "OwnMetallic", "s", "0.0"),
    ("Specular", "OwnSpecular", "s", "0.0"),
    ("Roughness", "OwnRoughness", "s", "1.0"),
    ("Emissive", "OwnEmissive", "v3", "SensorEmissive"),
    ("Opacity", "OwnOpacity", "s", "1.0"),
)


def build_sensor_switch():
    fn = fresh_function(P_SWITCH, "A material's own surface where Flag is 0, untouched; a sensor's emissive-only "
                                  "look where it is 1. Built by Content/Python/thermal_scene_build.py.")
    scalar = unreal.FunctionInputType.FUNCTION_INPUT_SCALAR
    vec3 = unreal.FunctionInputType.FUNCTION_INPUT_VECTOR3
    flag = fn_input(fn, "Flag", scalar, 0, 0)
    sensor = fn_input(fn, "SensorEmissive", vec3, 99, 1200)
    for k, (out, own, kind, look) in enumerate(SWITCHED):
        y = 200 * (k + 1)
        own_in = fn_input(fn, own, vec3 if kind == "v3" else scalar, k + 1, y)
        out_type = (unreal.CustomMaterialOutputType.CMOT_FLOAT3 if kind == "v3"
                    else unreal.CustomMaterialOutputType.CMOT_FLOAT1)
        pins = ("Flag", "Own", "SensorEmissive") if look == "SensorEmissive" else ("Flag", "Own")
        # NOTE: a branch, not a lerp: where Flag is 0 the own value is returned as it came, so a view without the bit
        # draws exactly what the material drew before it was edited.
        node = custom(fn, -300, y, "SensorSwitch " + out,
                      "[branch] if (Flag > 0.5) { return %s; }\nreturn Own;" % look, out_type, pins)
        wire(flag, node, "Flag")
        wire(own_in, node, "Own")
        if look == "SensorEmissive":
            wire(sensor, node, "SensorEmissive")
        wire(node, fn_output(fn, out, k, y), "")
    drop_unused_pins(fn)
    MEL.update_material_function(fn)
    if not EAL.save_asset(P_SWITCH, only_if_is_dirty=False):
        raise RuntimeError("could not save " + P_SWITCH)
    nodes = dump_nodes(fn, "MF_SensorSwitch")
    if nodes != 2 + 3 * len(SWITCHED):
        raise RuntimeError("MF_SensorSwitch has %d nodes, built %d" % (nodes, 2 + 3 * len(SWITCHED)))
    log("MF_SensorSwitch: %d nodes" % nodes)


def build_thermal_scene(values_rt, bit):
    fn = fresh_function(P_SCENE, "Material mode: the scene values a landscape's thermal look reads, from the table in "
                                 "the thermal view and from MPC_ThermalScene elsewhere. Built by "
                                 "Content/Python/thermal_scene_build.py; do not edit by hand.")
    mpc = EAL.load_asset(P_MPC)
    if mpc is None:
        raise RuntimeError("missing " + P_MPC)
    flag = fn_expr(fn, unreal.MaterialExpressionPostVolumeUserFlagTest, -1200, 0)
    flag.set_editor_property("const_bit_index", bit)
    t_values = texture_object(fn, values_rt, -1200, 100)
    for k, (name, thermal) in enumerate(SCENE_READS):
        y = 250 * (k + 1)
        read = fn_expr(fn, unreal.MaterialExpressionCollectionParameter, -900, y)
        read.set_editor_property("collection", mpc)
        read.set_editor_property("parameter_name", name)
        vector = name in SCENE_VECTORS
        out_type = (unreal.CustomMaterialOutputType.CMOT_FLOAT4 if vector
                    else unreal.CustomMaterialOutputType.CMOT_FLOAT1)
        # NOTE: a branch, as MF_SensorSwitch's: where Flag is 0 the collection's value is returned as it came.
        node = custom(fn, -400, y, "ThermalScene " + name,
                      "[branch] if (Flag > 0.5) { return %s; }\nreturn Mpc;" % thermal, out_type,
                      ("Flag", "ValuesTex", "Mpc"))
        wire(flag, node, "Flag")
        wire(t_values, node, "ValuesTex")
        wire(read, node, "Mpc")
        wire(node, fn_output(fn, name, k, y), "")
    drop_unused_pins(fn)
    MEL.update_material_function(fn)
    if not EAL.save_asset(P_SCENE, only_if_is_dirty=False):
        raise RuntimeError("could not save " + P_SCENE)
    nodes = dump_nodes(fn, "MF_ThermalScene")
    if nodes != 2 + 3 * len(SCENE_READS):
        raise RuntimeError("MF_ThermalScene has %d nodes, built %d" % (nodes, 2 + 3 * len(SCENE_READS)))
    log("MF_ThermalScene: %d nodes, bit %d" % (nodes, bit))


def route_scene_reads(graph):
    """Route a material's or a material function's reads of SCENE_READS through one MF_ThermalScene call: every input
    a read fed (an expression's, a function input's preview, a material's pin) is fed by the call's output of the same
    name, and the read goes. Reads of the collection's other values stay. Returns the names routed (none
    when the graph had none left: a second run changes nothing)."""
    is_fn = isinstance(graph, unreal.MaterialFunction)
    exprs = list(MEL.get_material_function_expressions(graph) if is_fn else MEL.get_material_expressions(graph))
    names = {n for n, _ in SCENE_READS}
    reads = [e for e in exprs if isinstance(e, unreal.MaterialExpressionCollectionParameter)
             and e.get_editor_property("collection") is not None
             and e.get_editor_property("collection").get_path_name().split(".")[0] == P_MPC
             and str(e.get_editor_property("parameter_name")) in names]
    if not reads:
        return []
    call = None
    for e in exprs:
        if isinstance(e, unreal.MaterialExpressionMaterialFunctionCall):
            f = e.get_editor_property("material_function")
            if f is not None and f.get_path_name().split(".")[0] == P_SCENE:
                call = e
    if call is None:
        x = min(r.get_editor_property("material_expression_editor_x") for r in reads) - 400
        y = min(r.get_editor_property("material_expression_editor_y") for r in reads)
        call = (MEL.create_material_expression_in_function(graph, unreal.MaterialExpressionMaterialFunctionCall, x, y)
                if is_fn else
                MEL.create_material_expression(graph, unreal.MaterialExpressionMaterialFunctionCall, x, y))
        if call is None or not call.set_material_function(EAL.load_asset(P_SCENE)):
            raise RuntimeError("could not call MF_ThermalScene in %s" % graph.get_path_name())
    named = [(r, str(r.get_editor_property("parameter_name"))) for r in reads]

    def read_name(node):
        """The routed name a node reads, or None when it is not one of the reads."""
        return next((n for r, n in named if node is not None and node == r), None)

    for e in exprs:
        if read_name(e):
            continue
        pins = [str(n) for n in MEL.get_material_expression_input_names(e)]
        peers = list(MEL.get_inputs_for_material_function_expression(graph, e) if is_fn
                     else MEL.get_inputs_for_material_expression(graph, e))
        for pin, peer in zip(pins, peers):
            if read_name(peer):
                wire(call, e, pin, read_name(peer))
    if not is_fn:
        for prop in MATERIAL_PINS:
            if not hasattr(unreal.MaterialProperty, prop):
                continue
            try:
                src = MEL.get_material_property_input_node(graph, getattr(unreal.MaterialProperty, prop))
            except Exception:  # noqa: BLE001 - a pin the material has no input for
                continue
            if read_name(src) and not MEL.connect_material_property(call, read_name(src),
                                                                    getattr(unreal.MaterialProperty, prop)):
                raise RuntimeError("could not connect MF_ThermalScene.%s to %s" % (read_name(src), prop))
    for r in reads:
        if is_fn:
            delete_node(graph, r)
        else:
            MEL.delete_material_expression(graph, r)
    return sorted({n for _, n in named})


def route_landscape_functions():
    """Route the plugin's landscape functions' scene reads through MF_ThermalScene; saved when changed."""
    out = {}
    for path in LANDSCAPE_FUNCTIONS:
        fn = EAL.load_asset(path)
        if fn is None:
            raise RuntimeError("missing " + path)
        routed = route_scene_reads(fn)
        out[path] = routed
        if routed:
            MEL.update_material_function(fn)
            if not EAL.save_asset(path, only_if_is_dirty=False):
                raise RuntimeError("could not save " + path)
        left = [str(e.get_editor_property("parameter_name")) for e in MEL.get_material_function_expressions(fn)
                if isinstance(e, unreal.MaterialExpressionCollectionParameter)
                and str(e.get_editor_property("parameter_name")) in {n for n, _ in SCENE_READS}]
        if left:
            raise RuntimeError("%s still reads %s from the collection" % (path, left))
        log("%s: routed %s" % (path, routed or "nothing (done before)"))
    return out


def build():
    """Make or rebuild the seven assets, and route the landscape functions. Returns a dict for the result file; raises
    on any failure."""
    os.makedirs(OUT_DIR, exist_ok=True)
    row_slot, bit = settings()
    index_rt = make_table(P_INDEX, unreal.TextureRenderTargetFormat.RTF_R32F, INDEX_SIZE)
    values_rt = make_table(P_VALUES, unreal.TextureRenderTargetFormat.RTF_RGBA32F, VALUES_SIZE)
    history_rt = make_table(P_HISTORY, unreal.TextureRenderTargetFormat.RTF_R32F, HISTORY_SIZE)
    pictures_rt = make_table(P_PICTURES, unreal.TextureRenderTargetFormat.RTF_R8, PICTURES_SIZE, mips=True)
    build_thermal_side(index_rt, values_rt, history_rt, pictures_rt, row_slot, bit)
    build_sensor_switch()
    build_thermal_scene(values_rt, bit)
    routed = route_landscape_functions()
    return {"row_slot": row_slot, "view_user_flag_bit": bit, "index": P_INDEX, "values": P_VALUES, "history": P_HISTORY, "pictures": P_PICTURES,
            "functions": [P_SIDE, P_SWITCH, P_SCENE], "routed": routed}


def main():
    result = {}
    try:
        result.update(build())
        result["status"] = "ok"
    except Exception:  # noqa: BLE001 - reported in the result file
        result.update(status="error", traceback=traceback.format_exc())
        unreal.log_error("[THERMAL-BUILD] FAILED:\n" + result["traceback"])
    result["log"] = LOG
    os.makedirs(OUT_DIR, exist_ok=True)
    with open(os.path.join(OUT_DIR, "build_result.json"), "w", encoding="utf-8") as fh:
        json.dump(result, fh, indent=2, default=str)
    unreal.log("[THERMAL-BUILD] DONE status=%s" % result["status"])
    unreal.SystemLibrary.quit_editor()


if __name__ == "__main__":
    main()
