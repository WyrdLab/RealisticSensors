r"""thermal_scene_prepare.py — the scene tool of the thermal camera's material mode (EThermalSourceMode::Material).

Material mode swaps no material: each scene material carries a switch and a thermal side, which the thermal camera turns
on in its own view. This tool puts them into the materials a map uses. Per map it:

  0. loads every actor of a partitioned world (world partition, which opens with few of its actors loaded): every data
     layer is set loaded in the editor and every actor the partition lists is loaded; it says how many (`partitioned`)
     and fails, naming them, when any of them is not loaded then. Distance-view (HLOD) actors are made by the HLOD
     builder and are not loaded with the others: counted, not walked (one the editor shows already is walked, and its
     slots are refused at step 2);
  1. walks every mesh component of every actor (a landscape's components: step 8) and collects the material of each slot
     some section of its mesh draws (every slot where that cannot be told), and the base material under it. A component the game does not draw as placed (hidden in game, or not visible) is
     skipped: nothing is edited or saved for it (`not_drawn`); should the game show it, the sensor leaves it out and
     names it. A component one of whose slots draws a material the config's `not_surfaces` names (a sky dome whose
     material does not say it is a sky) is tagged RS_ThermalNotSurface instead (Thermal/ThermalNonSurface.h: the sensor
     keeps it out of the thermal picture, so what is behind it shows, or the sky model), each named under
     `not_surfaces`; its materials are not edited for it;
  2. COPIES a base material that the project cannot edit (an engine or another plugin's material: its path is not
     under /Game/) into `copy_folder`, named from its full path (/Engine/BasicShapes/BasicShapeMaterial ->
     Engine_BasicShapes_BasicShapeMaterial, so two materials of one name never share a copy), and points every slot of
     this map that used it at the copy. Each library that binds the original to a type gets the same binding for the
     copy, so the sensor reads the copy as the original's type; a library the tool cannot save (not
     under /Game/) refuses that material instead. A slot that draws an instance of such a material: each instance of
     its chain that the project cannot edit is copied too (named the same way, its library bindings copied), the
     copies chained onto the copy of the original, and the project's own instance nearest the original takes the top
     copy as its parent (a slot that drew a copied instance points at its copy). A slot whose change would not be kept is
     refused, named with why (`refused_slots`): a slot of a component the actor's construction script makes, of a
     packed level actor (packing the level makes its components anew) or of a distance-view (HLOD) actor (the HLOD
     builder makes it anew);
  3. EDITS each base material: adds a scalar parameter ThermalColumn, MF_ThermalSide, and MF_SensorSwitch between the
     material's own BaseColor, Metallic, Specular, Roughness, Emissive and Opacity and its pins (an unconnected pin gets
     the engine's default as a constant: BaseColor 0, Metallic 0, Specular 0.5, Roughness 0.5, Emissive 0, Opacity 1).
     The switch draws a see-through material solid in the thermal view (Opacity 1 there): glass is opaque to a thermal
     camera, and an instance that makes an opaque material see-through draws solid the same way. A see-through
     material also writes custom depth where its opacity is 1, which is the thermal view alone (its opacity mask clip
     value set to 1), so the thermal side keeps the nearest see-through surface. Thin glass (coloured transmittance: a
     thin translucent shading model under Substrate) also has its transmittance colour and coverage routed through
     the thermal side's flag, black and 1 in the thermal view, so it draws solid there too (a Substrate front material
     is refused). A material
     that uses material attributes from one Make Material Attributes node is edited the same way at that node's
     inputs; one whose attributes come from anything else (a function call, a blend, a layer stack) gets a Break
     Material Attributes node after that source, feeding the switch, and a Set Material Attributes node that sets the
     switch's six values on the source's attributes (URsThermalBranchPinLibrary::WireSwitchAroundAttributes). Either
     way its other attributes (normal, the cut-out, vertex and depth offsets, custom ones) stay as they are. Every pin it
     wires has its "use constant" flag cleared, edited now or before (Thermal/ThermalBranchPins.h: with the flag set
     the engine compiles the pin's old constant, not the switch). A material already edited is otherwise left as it is
     but for its column, a pin an earlier version of the switch did not carry (Opacity), which is wired through it
     now, and its colour: every edited material carries a scalar parameter ThermalColourMean, wired with the material's
     own BaseColor (the same source the switch takes) into MF_ThermalSide (RS ADR-0058: the thermal camera's absorption
     detail), and its own Roughness, from the switch's source too (RS ADR-0060: how far it mirrors; -1, no mirror,
     where nothing is on that pin). A material that
     lacks them gets the node and the three wires, and nothing else. Refused, with the reason: a material that is not a surface material, a sky material (the sky model
     fills the sky), one that is not opaque, masked, translucent or alpha composite (additive and modulated blends
     cannot be drawn solid), that uses material attributes with nothing wired to them, or that has no editor graph;
  4. sets each material's column from the libraries' bindings, the way the sensor reads them (column 0 = no type,
     1 + i = library type i): a material's from its direct uses (slots that draw it, not an instance), when they all
     agree, each use's from the mesh binding that covers its slot, else from its material bindings (direct_column);
     an instance's, as the instance's own parameter value, from the mesh binding that covers its slot (which decides
     first, as in the sensor), else from its own material binding (an instance bound by neither reads its parent's,
     and carries the one it read before when its base took its direct uses' column). Libraries that give one material
     different columns refuse it; one material or instance in two slots of different columns keeps the first and is
     reported (`slot_column_clashes`);
     It also measures each material's and each drawn instance's mean colour (MeanOwnColour: the mean linear luminance
     of its own BaseColor over the surfaces of the map that draw it, by their area; of one that no mesh of the first map
     naming it draws, over one tile of its texture coordinates) and writes it as ThermalColourMean, an instance's
     as its own parameter value where it differs from the one it reads from its parent. A value is written only when the
     measure is more than COLOUR_MEAN_STEP from the one there, so a second run changes nothing. A masked material's mean
     is over the points its cut-out leaves. A colour that hangs on an instance's random number or on the custom data of the
     map's instances is averaged over them. What the measuring cannot know (the side it is looked at from, custom data
     that only the running game gives) is tried at several values. `colour_assumed` names what was averaged over and what
     was tried, each with how far the mean moves. One that moves too far over what was tried, or that reads what cannot be
     shown to it at all (a landscape's layers, the scene's other pictures), is written as -1, and the surface then has no
     absorption detail: `colour_unmeasured` names each with why (an instance the project cannot save is named there too, and reads its parent's mean). When the
     measuring itself fails (the engine's baking module does not load) the value there is kept, and `colour_failed` says
     why;
  5. sets the usage flags each edited material needs for the components that draw it;
  6. saves ONLY the packages it changed itself (an edited material, a copy, an instance whose column it set, an actor
     or map whose slots it pointed at a copy, a library it added a binding to), each backed up first when it exists
     on disk (`backup_dir`, the project-relative path kept; its manifest.json holds each original's sha256, each file
     the tool made, and the sha256 the tool left in each; the first backup of a file wins, and a file edited since the
     tool left it is refused: backup_and_save). It never saves a package outside /Game/ (the plugin's own functions
     included): a change that would need one refuses the material;
  7. reports, into `<out>/scene_result.json`: edited / refused and why, per material; the files backed up, saved and
     new; per map, the materials it still draws that carry no switch (`unswitched`), the actor files it saves (or, in a
     dry run, would save) to point slots at copies or to tag components (`actor_files`), and the landscapes whose outdated
     grass maps the save rebuilds (`grass_rebuilt_by_save`: the engine builds them at every editor save, so the grass
     every camera sees can change though the tool did not touch it);
  8. routes each landscape's material (each landscape component's own, else its landscape's): a landscape material
     built on the plugin's landscape functions (MF_Thermalize, MF_ThermalEnvT) has its thermal look already, behind the
     collection's ThermalPassActive; the functions read the scene's values through MF_ThermalScene
     (thermal_scene_build.py routes them), and so must the material's own reads of those values (a weather picture's
     rectangle, say): the tool routes them the same way (build_mod.route_scene_reads). The thermal view then draws the
     landscape's thermal look by the view's bit, with the table's values. An ordinary landscape material (one without
     those functions) takes the switch at steps 3 to 5 as a mesh's material does, each landscape component one slot
     of it (plain_terrain_uses; every material a component may draw: its own, its per-LOD ones and its hole material),
     and the sensor draws the terrain with one value set for each material it draws, taken as a mesh slot takes its
     type: the library's binding of the material, else the actor's, else the general values. A value set per painted
     layer is not in this version. One the project cannot edit is refused: a landscape's material is its components'
     alone, so no copy is made for it; the terrain's other materials are then reported left out, since the sensor
     leaves a component out when one of its materials has no switch. Reported per map under `landscapes`;
  9. edits the materials no map places, which the game puts on objects at run time: those `materials` names and every
     material under the folders `folders` names (run_sweep; reported under `swept`).

A material whose edit fails its check (check_edit: a failed compile, a pin the switch does not feed; it or an instance of
it past the 64 textures a shader takes, named with its count: check_instances) is put back (read again from its file, or a copy this run made deleted), refused by name with the reason,
and the run goes on (put_back_failed_edit). Garbage is collected between materials. The report is written whatever
happens, with what the run did up to an exception.

The way back: thermal_scene_restore.py, with plain Python and the editor closed, checks every file first (each still
as the tool left it, each backup whole), then puts every backed-up file back, deletes every file the tool made, checks
each restored file by its sha256 (the manifest's), and retires the manifest.

The thermal side's assets are made by thermal_scene_build.py; with "build": true the tool runs it first.

Config: `<out>/scene_config.json`:
    {"maps": ["/Game/Stages/S00_Static/S00_Static", ...], "copy_folder": "/Game/Stages/Materials/SensorSwitch",
     "libraries": ["/Game/.../DA_Library", ...] (the thermal libraries the project's sensors use; may be empty),
     "materials": ["/Game/.../M_SetAtRunTime", ...], "folders": ["/Game/.../RunTimeMaterials", ...] (step 9; both
     may be left out), "not_surfaces": ["/Game/.../M_SkyDome", ...] (step 1; may be left out),
     "backup_dir": "D:/.../backup", "build": true, "dry_run": false}
Output directory: $RS_THERMAL_SCENE_OUT, else the project's Saved/thermal_scene. The editor exits 0 whatever happens: read
the result file.

A light-like material (an additive or modulated blend) is edited only where it is one slot of a mesh that has a
surface slot too: its switch draws nothing of its own in the thermal view (Emissive 0 added, or a factor of 1), so
the mesh's surface slots are drawn and it adds nothing. On a component that is not a surface at all (every slot sky
or light-like, an effect, the stock sky sphere, the tag RS_ThermalNotSurface: Thermal/ThermalNonSurface.h) it is never
drawn in the thermal picture and is left as it is.

DEBT: alpha-holdout materials, a landscape material the project cannot edit, instances of a material the project
cannot edit that the project cannot save either, and the slots of packed level actors, construction-script and
distance-view (HLOD) components that draw such a material are refused or left out, not edited. The proper version edits
each of them (the packed level's source, the blueprint, the HLOD builder's settings). An ordinary terrain draws one
value set for each material it draws, whatever its paint; the proper version gives each painted layer its own.
"""

import hashlib
import json
import os
import re
import shutil
import time
import traceback

import unreal

import thermal_scene_build as build_mod

OUT_DIR = build_mod.OUT_DIR
COLUMN_PARAM = "ThermalColumn"   # Thermal/ThermalBranchTable.h, ColumnParameterName
COLOUR_MEAN_PARAM = "ThermalColourMean"   # Thermal/ThermalBranchTable.h, ColourMeanParameterName
COLOUR_MEAN_STEP = 0.005   # a stored mean this near the measured one stands
MEASURES_A_COLLECTION = 50   # instances measured between two garbage collections
# The report's lists of what became of each mean colour, in the order the log counts them.
COLOUR_LISTS = ("colour_measured", "colour_assumed", "colour_unmeasured", "colour_failed")
MARK = "RS sensor switch:"      # the Desc of every node this tool adds: how an edited material is recognised
UNCONNECTED = "unconnected %s"          # the rest of it on the constant that stands for a pin with nothing on it (wire_pin)
TYPED = "the value typed on %s"         # and on the constant that carries a value typed on a pin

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
    (MP.MP_OPACITY, "Opacity", 1.0),
)

LOG = []
# What this run has decided for instances: (the base material's path, the parameter) -> the instance's path -> the value.
DECIDED = {}


def log(msg):
    LOG.append(str(msg))
    unreal.log("[THERMAL-SCENE] " + str(msg))


def path_of(obj):
    return obj.get_path_name().split(".")[0] if obj is not None else None


def is_editable(path):
    return path.startswith("/Game/")


def copy_name(base_path):
    """The copy's asset name: the original's full path, so two materials of one name in different folders never share
    a copy (/Engine/BasicShapes/BasicShapeMaterial -> Engine_BasicShapes_BasicShapeMaterial)."""
    return base_path.strip("/").replace("/", "_")


def has_switch(mat):
    """Whether a slot's material carries the switch (its base material has the column parameter the sensor reads)."""
    base = mat.get_base_material() if mat is not None else None
    if base is None:
        return False
    try:
        return COLUMN_PARAM in [str(n) for n in MEL.get_scalar_parameter_names(base)]
    except Exception:  # noqa: BLE001 - an older API: fall back on the tool's own mark
        return is_edited(base)


NOT_SURFACE_TAG = "RS_ThermalNotSurface"   # Thermal/ThermalNonSurface.h, NotSurfaceTag
STOCK_SKY_CLASS = "/Engine/EngineSky/BP_Sky_Sphere.BP_Sky_Sphere_C"
STOCK_SKY_MATERIAL = "/Engine/EngineSky/M_Sky_Panning_Clouds2"


def is_stock_sky_sphere(actor):
    """An actor of the engine's stock sky sphere, or of a blueprint made from it."""
    sky = unreal.load_object(None, STOCK_SKY_CLASS)
    return sky is not None and unreal.MathLibrary.class_is_child_of(actor.get_class(), sky)


def drawn_in_game(actor, comp):
    """Whether the game draws a component as placed: not hidden in game (its flag or its actor's) and visible."""
    return comp.is_visible() and not comp.get_editor_property("hidden_in_game") and not actor.get_editor_property("hidden")


def mesh_components(world, not_drawn=None):
    """The mesh components a thermal picture may draw as surfaces: not a landscape's, not editor-only, drawn in a game
    as placed (drawn_in_game; one that is not is added to not_drawn as actor.component, when given), and not marked or
    known as not a surface (the tag RS_ThermalNotSurface on the component or its actor, the stock sky sphere)."""
    out = []
    for actor in unreal.GameplayStatics.get_all_actors_of_class(world, unreal.Actor):
        actor_not_surface = NOT_SURFACE_TAG in [str(t) for t in actor.tags] or is_stock_sky_sphere(actor)
        for comp in actor.get_components_by_class(unreal.MeshComponent):
            if "Landscape" in comp.get_class().get_name():
                continue
            # An editor-only component (a camera's proxy mesh) is never in a game's picture: not edited.
            if comp.get_editor_property("is_editor_only") or actor.get_editor_property("is_editor_only_actor"):
                continue
            if actor_not_surface or NOT_SURFACE_TAG in [str(t) for t in comp.component_tags]:
                continue
            if not drawn_in_game(actor, comp):
                if not_drawn is not None:
                    not_drawn.append("%s.%s" % (actor.get_name(), comp.get_name()))
                continue
            out.append((actor, comp))
    return out


HLOD_CLASS = "/Script/Engine.WorldPartitionHLOD"
PACKED_LEVEL_CLASS = "/Script/Engine.PackedLevelActor"


def is_of_class(cls, path):
    base = unreal.load_class(None, path)
    return base is not None and unreal.MathLibrary.class_is_child_of(cls, base)


def slot_change_lost(actor, comp):
    """Why a slot or a tag set on this component in the level would not be kept, or None: a distance-view (HLOD)
    actor's component (the HLOD builder makes it anew), a packed level actor's (packing the level makes its components
    anew), one its actor's construction script makes (made anew whenever the script runs)."""
    if is_of_class(actor.get_class(), HLOD_CLASS):
        return "a distance-view (HLOD) actor's component: the HLOD builder makes it anew"
    if is_of_class(actor.get_class(), PACKED_LEVEL_CLASS):
        return "a packed level actor's component: packing the level again makes it anew"
    if unreal.RsThermalBranchPinLibrary.component_creation_method(comp) == "construction script":
        return "made by its actor's construction script, which makes it anew whenever it runs"
    return None


def actor_descs():
    """The partition's actor descriptions of the editor's world (an empty list when it lists none)."""
    got = unreal.WorldPartitionBlueprintLibrary.get_actor_descs()
    if isinstance(got, tuple):   # (found, descriptions), or the descriptions alone, by how the binding returns them
        got = got[1] if got[0] else []
    return list(got or [])


def load_every_actor(world, map_path, report):
    """Step 0: in a partitioned world, set every data layer loaded in the editor and load every actor the partition
    lists. Fills report["partitioned"][map_path]; raises, naming them, when an actor is not loaded then (but for the
    distance-view (HLOD) actors, which are the HLOD builder's: counted). Nothing for a world that is not partitioned."""
    if not unreal.RsThermalBranchPinLibrary.is_partitioned_world(world):
        return
    t0 = time.time()
    dls = unreal.get_editor_subsystem(unreal.DataLayerEditorSubsystem)
    layers = list(dls.get_all_data_layers() or [])
    for layer in layers:
        dls.set_data_layer_is_loaded_in_editor(layer, True, False)
    descs = actor_descs()
    unreal.WorldPartitionBlueprintLibrary.load_actors([d.get_editor_property("guid") for d in descs])
    missing, distance = [], 0
    for d in descs:
        if unreal.find_object(None, str(d.get_editor_property("actor_path"))) is not None:
            continue
        cls = d.get_editor_property("native_class")
        if cls is not None and is_of_class(cls, HLOD_CLASS):
            distance += 1
            continue
        missing.append("%s (%s)" % (d.get_editor_property("label") or d.get_editor_property("name"),
                                    cls.get_name() if cls is not None else "no class"))
    entry = report["partitioned"][map_path] = {
        "actors_listed": len(descs), "loaded": len(descs) - distance - len(missing), "data_layers_loaded": len(layers),
        "distance_view_not_loaded": distance, "not_loaded": missing, "seconds": round(time.time() - t0, 1)}
    log("%s is partitioned: loaded %d of its %d actors (%d data layers set loaded; %d distance-view actors are the HLOD "
        "builder's, not loaded) in %.1f s" % (map_path, entry["loaded"], len(descs), len(layers), distance,
                                             entry["seconds"]))
    if missing:
        raise RuntimeError("%s: %d of its actors could not be loaded, so the tool would miss what they draw: %s" %
                           (map_path, len(missing), ", ".join(missing[:20])))


def drawn_slots(comp):
    """A component's slots some section of its mesh draws, as (index, material) (the sensor judges these alone:
    RS::Thermal::Branch::DrawnSlots); every slot when that cannot be told (no render data yet, a kind of component
    without sections)."""
    return [(i, comp.get_material(i)) for i in unreal.RsThermalBranchPinLibrary.drawn_slots(comp)]


def tag_not_surfaces(world, cfg, report, map_path, walked, changed):
    """Step 1's list: every walked component one of whose slots draws a material `not_surfaces` names gets the tag
    RS_ThermalNotSurface (not in a dry run), named under report["not_surfaces"][map_path]; one whose tag would not be
    kept (slot_change_lost) is named with why. Returns the walked components left to edit for."""
    names = set(p.split(".")[0] for p in (cfg.get("not_surfaces") or []))
    if not names:
        return walked
    out, listed = [], report["not_surfaces"].setdefault(map_path, [])
    for actor, comp in walked:
        hit = None
        for i, slot in drawn_slots(comp):
            if slot is not None and (path_of(slot) in names or path_of(slot.get_base_material()) in names):
                hit = path_of(slot)
                break
        if hit is None:
            out.append((actor, comp))
            continue
        item = {"component": "%s.%s" % (actor.get_name(), comp.get_name()), "material": hit}
        lost = slot_change_lost(actor, comp)
        if lost:
            item["state"] = "refused: " + lost
        elif cfg.get("dry_run"):
            item["state"] = "would tag"
        else:
            actor.modify()
            comp.modify()
            comp.set_editor_property("component_tags", list(comp.component_tags) + [unreal.Name(NOT_SURFACE_TAG)])
            changed.append(actor.get_package())
            item["state"] = "tagged"
        listed.append(item)
        log("%s: %s draws %s, which the config names as not a surface: %s" % (map_path, item["component"], hit,
                                                                              item["state"]))
    return out


def slot_kind(slot):
    """'sky', 'light' (additive, modulated or holdout) or 'surface', as the sensor reads a slot
    (Thermal/ThermalNonSurface.h, IsSkyMaterial and IsLightLikeMaterial)."""
    base = slot.get_base_material()
    if base is not None and (base.get_editor_property("is_sky") or path_of(base) == STOCK_SKY_MATERIAL):
        return "sky"
    blend = slot.get_editor_property("blend_mode") if isinstance(slot, unreal.Material) else slot.get_blend_mode()
    if blend in (unreal.BlendMode.BLEND_ADDITIVE, unreal.BlendMode.BLEND_MODULATE, unreal.BlendMode.BLEND_ALPHA_HOLDOUT):
        return "light"
    return "surface"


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


# The Make Material Attributes node's input for each of PINS, by the pin's MF_SensorSwitch name.
MAKE_PINS = {"BaseColor": "BaseColor", "Metallic": "Metallic", "Specular": "Specular", "Roughness": "Roughness",
             "Emissive": "EmissiveColor", "Opacity": "Opacity"}

# The blend modes the switch can draw solid: opaque and masked draw so anyway; a translucent material draws its thermal
# side at Opacity 1, which replaces what is behind it, and so does a premultiplied (alpha composite) one: the engine
# draws it in the same translucent pass (MaterialShared.cpp: it reuses MATERIALBLENDING_TRANSLUCENT), blended One,
# InverseSourceAlpha, which at Opacity 1 keeps the surface's colour alone. The sensor accepts the same two
# (ThermalSensor.cpp, ResolveBranchRows). An additive or modulated one would still add to or scale what is behind it.
# Thin glass (coloured transmittance: a thin translucent shading model under Substrate, or that blend mode set) also
# scales what is behind it by its transmittance colour and coverage: the tool routes both through the thermal side's
# flag, black and 1 in the thermal view (RsThermalBranchPinLibrary.wire_thin_translucent_through_switch), so it draws
# solid there too; the sensor refuses thin glass whose transmittance is not routed.
SOLID_BLENDS = ("BLEND_OPAQUE", "BLEND_MASKED", "BLEND_TRANSLUCENT", "BLEND_ALPHA_COMPOSITE",
                "BLEND_TRANSLUCENT_COLORED_TRANSMITTANCE")
SEE_THROUGH_BLENDS = ("BLEND_TRANSLUCENT", "BLEND_ALPHA_COMPOSITE", "BLEND_TRANSLUCENT_COLORED_TRANSMITTANCE")
# The light-like blends the switch can make draw nothing in the thermal view: Emissive 0 added, or a factor of 1.
LIGHT_BLENDS = ("BLEND_ADDITIVE", "BLEND_MODULATE")


def is_see_through(mat):
    """Whether a material or instance draws see-through (its own blend mode, or an instance's override of it)."""
    blend = mat.get_editor_property("blend_mode") if isinstance(mat, unreal.Material) else mat.get_blend_mode()
    return blend in [getattr(unreal.BlendMode, b) for b in SEE_THROUGH_BLENDS]


def is_thin_glass(mat):
    """Whether a base material draws as thin glass: the blend mode the engine gives it, as the sensor reads it
    (UMaterial::GetBlendMode turns a thin translucent shading model into coloured transmittance under Substrate)."""
    return mat.get_blend_mode() == unreal.BlendMode.BLEND_TRANSLUCENT_COLORED_TRANSMITTANCE


def nearest_surface_settings(mat, see_through_users):
    """A see-through surface writes custom depth where its opacity is 1, which is the thermal view alone (the switch
    gives Opacity 1 there; its own opacity, below 1, writes none elsewhere): the thermal side keeps the nearest
    see-through surface by it (thermal_scene_build.py, SIDE_CODE). On the base material: custom depth writes allowed
    when it or an instance of it in the map draws see-through (the flag acts on see-through draws only), and its opacity
    mask clip value 1 when it is see-through itself (an opaque or masked base keeps its own: an instance that makes it
    see-through carries 1 as an override, instance_nearest_surface). Returns the settings changed, by name."""
    changed = []
    allow = "allow_translucent_custom_depth_writes"
    if (is_see_through(mat) or see_through_users) and not mat.get_editor_property(allow):
        mat.set_editor_property(allow, True)
        changed.append(allow)
    if is_see_through(mat) and mat.get_editor_property("opacity_mask_clip_value") != 1.0:
        mat.set_editor_property("opacity_mask_clip_value", 1.0)
        changed.append("opacity_mask_clip_value")
    return changed


def instance_nearest_surface(inst):
    """A see-through instance carries an opacity mask clip value of 1 as an override of its own
    (nearest_surface_settings). True when it changed."""
    return unreal.RsThermalBranchPinLibrary.set_opacity_mask_clip_override(inst, 1.0)


def attributes_node(mat):
    """The Make Material Attributes node that feeds a material-attributes material's one pin, or None."""
    if not mat.get_editor_property("use_material_attributes"):
        return None
    node = MEL.get_material_property_input_node(mat, MP.MP_MATERIAL_ATTRIBUTES)
    return node if isinstance(node, unreal.MaterialExpressionMakeMaterialAttributes) else None


def attributes_source(mat):
    """Whatever feeds a material-attributes material's one pin (a Make node, a function call, a blend), or None."""
    if not mat.get_editor_property("use_material_attributes"):
        return None
    return MEL.get_material_property_input_node(mat, MP.MP_MATERIAL_ATTRIBUTES)


def refusal(mat):
    """Why this base material cannot be edited, or None."""
    try:
        if mat.get_editor_property("material_domain") != unreal.MaterialDomain.MD_SURFACE:
            return "not a surface material"
        if mat.get_editor_property("is_sky") or path_of(mat) == STOCK_SKY_MATERIAL:
            return "a sky material (the sensor keeps the sky out of the thermal picture: the sky model fills it)"
        if mat.get_editor_property("blend_mode") not in [getattr(unreal.BlendMode, b) for b in SOLID_BLENDS + LIGHT_BLENDS]:
            return ("not opaque, masked, translucent, alpha composite, additive or modulated (an alpha holdout cuts "
                    "what is behind it: no switch can make it draw nothing)")
        if mat.get_editor_property("use_material_attributes") and attributes_source(mat) is None:
            return "uses material attributes with nothing wired to them"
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


def make_input(mat, make, pin):
    """(source node, its output name) wired into the Make Material Attributes node's input pin, or (None, "")."""
    names = [str(n) for n in MEL.get_material_expression_input_names(make)]
    peers = list(MEL.get_inputs_for_material_expression(mat, make))
    src = peers[names.index(pin)] if pin in names else None
    if src is None:
        return None, ""
    got = MEL.get_input_node_output_name_for_material_expression(make, src)
    if isinstance(got, tuple):   # (found, output name), or the name alone, by how the binding returns an out-param
        got = got[1] if got[0] else ""
    return src, (got or "")


def wire_pin(mat, sw, make, k, prop, name, default, x0):
    """Put MF_SensorSwitch between one of PINS and what feeds it: the pin's own source (or, for an unconnected pin, a
    constant: the value typed on it in the material editor, else the engine's default) into the switch's Own<name>, the
    switch's <name> into the pin. Returns the nodes added."""
    added = 0
    if make is not None:
        src, out = make_input(mat, make, MAKE_PINS[name])
    else:
        src = MEL.get_material_property_input_node(mat, prop)
        out = (MEL.get_material_property_input_node_output_name(mat, prop) or "") if src is not None else ""
    if src is not None:
        wire(src, sw, "Own" + name, out)
    else:
        y = -1000 + 100 * k
        typed = typed_value(mat, prop, default)
        value, desc = (default, UNCONNECTED % name) if typed is None else (typed, TYPED % name)
        c = expr(mat, unreal.MaterialExpressionConstant3Vector if isinstance(default, tuple)
                 else unreal.MaterialExpressionConstant, x0 + 300, y, desc)
        set_constant(c, value)
        wire(c, sw, "Own" + name)
        added += 1
    if make is not None:
        wire(sw, make, MAKE_PINS[name], name)
    elif not MEL.connect_material_property(sw, name, prop):
        raise RuntimeError("could not connect MF_SensorSwitch.%s to the material's pin" % name)
    return added


def set_constant(node, value):
    """Set a Constant node's number, or a Constant3Vector node's colour."""
    if isinstance(value, tuple):
        node.set_editor_property("constant", unreal.LinearColor(value[0], value[1], value[2], 1.0))
    else:
        node.set_editor_property("r", float(value))


def typed_value(mat, prop, default):
    """The value somebody typed on a material's pin in the material editor, of default's kind, or None. A Make Material
    Attributes node's inputs carry none."""
    answer = unreal.RsThermalBranchPinLibrary.typed_pin_value(mat, prop)
    if not isinstance(answer, tuple):   # (found, value), or the value alone (None when not found), by the binding
        answer = (answer is not None, answer)
    if not answer[0]:
        return None
    return (answer[1].r, answer[1].g, answer[1].b) if isinstance(default, tuple) else answer[1].r


def restore_typed_values(mat):
    """A material edited before this tool read the values typed on its pins draws the engine's defaults in their place, in
    every camera's picture: put each value back into the constant that stands for the pin. Returns the pins' names."""
    done = []
    for prop, name, default in PINS:
        node = switch_source(mat, "Own" + name)
        if node is None or str(node.get_editor_property("desc")) != "%s %s" % (MARK, UNCONNECTED % name):
            continue
        typed = typed_value(mat, prop, default)
        if typed is not None:
            set_constant(node, typed)
            node.set_editor_property("desc", "%s %s" % (MARK, TYPED % name))
            done.append(name)
    return done


def light_factor(mat):
    """What a light-like material draws in the thermal view, so that it changes nothing behind it: 0 added for an
    additive blend, a factor of 1 for a modulated one; None for any other blend."""
    blend = mat.get_editor_property("blend_mode")
    if blend == unreal.BlendMode.BLEND_ADDITIVE:
        return 0.0
    if blend == unreal.BlendMode.BLEND_MODULATE:
        return 1.0
    return None


def edit(mat, column):
    """Put the switch and the thermal side into one base material. Returns the nodes added. A light-like material's
    switch draws a constant in the thermal view (light_factor), not the thermal side's value: it adds nothing."""
    make = attributes_node(mat)
    x0 = -1600
    col = expr(mat, unreal.MaterialExpressionScalarParameter, x0, -1200, "the material's thermal column")
    col.set_editor_property("parameter_name", COLUMN_PARAM)
    col.set_editor_property("default_value", float(column))
    side = expr(mat, unreal.MaterialExpressionMaterialFunctionCall, x0 + 300, -1200, "MF_ThermalSide")
    side.set_editor_property("material_function", EAL.load_asset(build_mod.P_SIDE))
    MEL.update_material_function(side.get_editor_property("material_function"))
    wire(col, side, "Column")
    wire(colour_mean_node(mat, x0), side, "ColourMean")
    sw = expr(mat, unreal.MaterialExpressionMaterialFunctionCall, x0 + 700, -1200, "MF_SensorSwitch")
    sw.set_editor_property("material_function", EAL.load_asset(build_mod.P_SWITCH))
    wire(side, sw, "Flag", "Flag")
    added = 4
    factor = light_factor(mat)
    if factor is None:
        wire(side, sw, "SensorEmissive", "Emissive")
    else:
        c = expr(mat, unreal.MaterialExpressionConstant3Vector, x0 + 300, -1400, "light-like: draws nothing")
        c.set_editor_property("constant", unreal.LinearColor(factor, factor, factor, 1.0))
        wire(c, sw, "SensorEmissive")
        added += 1
    if make is None and mat.get_editor_property("use_material_attributes"):
        # Attributes from anything but a Make node: Break after the source into the switch, Set the switch's values on
        # the source's attributes, so the source's other attributes pass on as they are.
        brk = expr(mat, unreal.MaterialExpressionBreakMaterialAttributes, x0 + 300, -800, "the material's own attributes")
        st = expr(mat, unreal.MaterialExpressionSetMaterialAttributes, x0 + 1100, -1200,
                  "the switch's values set on the material's own attributes")
        why = unreal.RsThermalBranchPinLibrary.wire_switch_around_attributes(mat, brk, sw, st)
        if why:
            raise RuntimeError("%s: %s" % (path_of(mat), why))
        wire_own_colour(mat)
        wire_own_roughness(mat)
        return added + 2
    for k, (prop, name, default) in enumerate(PINS):
        added += wire_pin(mat, sw, make, k, prop, name, default, x0)
    wire_own_colour(mat)
    wire_own_roughness(mat)
    return added


def colour_mean_node(mat, x0):
    """A new ThermalColourMean parameter in a base material, not measured yet (-1)."""
    node = expr(mat, unreal.MaterialExpressionScalarParameter, x0, -1100, "the mean luminance of the material's colour")
    node.set_editor_property("parameter_name", COLOUR_MEAN_PARAM)
    node.set_editor_property("default_value", -1.0)
    return node


def wire_own_colour(mat):
    """The material's own BaseColor into its MF_ThermalSide call, from the source its switch takes; True when wired
    now."""
    why, wired = unreal.RsThermalBranchPinLibrary.wire_own_colour_to_side(mat)
    if why:
        raise RuntimeError("%s: its colour cannot be wired into MF_ThermalSide: %s" % (path_of(mat), why))
    return wired


def wire_own_roughness(mat):
    """The material's own Roughness into its MF_ThermalSide call, from the source its switch takes; True when wired
    now. A material with nothing on its Roughness pin gets -1 there: nobody said how smooth it is, so it mirrors nothing
    (RS ADR-0060), though the switch hands on the 0.5 the engine draws such a pin with (wire_pin)."""
    source = switch_source(mat, "OwnRoughness")
    if source is not None and str(source.get_editor_property("desc")) == "%s %s" % (MARK, UNCONNECTED % "Roughness"):
        return wire_no_roughness(mat)
    why, wired = unreal.RsThermalBranchPinLibrary.wire_own_roughness_to_side(mat)
    if why:
        raise RuntimeError("%s: its roughness cannot be wired into MF_ThermalSide: %s" % (path_of(mat), why))
    return wired


def switch_source(mat, pin):
    """The node wired into an input of the material's MF_SensorSwitch call, or None."""
    sw = function_call(mat, build_mod.P_SWITCH)
    names = [str(n) for n in MEL.get_material_expression_input_names(sw)] if sw is not None else []
    return list(MEL.get_inputs_for_material_expression(mat, sw))[names.index(pin)] if pin in names else None


def wire_no_roughness(mat):
    """The constant -1 (no roughness known) into the MF_ThermalSide call's OwnRoughness; True when wired now."""
    side = function_call(mat, build_mod.P_SIDE)
    names = [str(n) for n in MEL.get_material_expression_input_names(side)]
    if list(MEL.get_inputs_for_material_expression(mat, side))[names.index("OwnRoughness")] is not None:
        return False
    node = expr(mat, unreal.MaterialExpressionConstant, -1600, -1000, "no roughness of its own: it mirrors nothing")
    node.set_editor_property("r", -1.0)
    wire(node, side, "OwnRoughness")
    return True


def add_missing_colour(mat):
    """An edited material whose MF_ThermalSide call was made before it took the material's colour: add the
    ThermalColourMean parameter and the two wires. Returns what was added; empty when it had them."""
    side = function_call(mat, build_mod.P_SIDE)
    if side is None:
        return []
    MEL.update_material_function(side.get_editor_property("material_function"))
    names = [str(n) for n in MEL.get_material_expression_input_names(side)]
    peers = list(MEL.get_inputs_for_material_expression(mat, side))
    done = []
    if "ColourMean" in names and peers[names.index("ColourMean")] is None:
        node = parameter_node(mat, COLOUR_MEAN_PARAM)
        wire(node if node is not None else colour_mean_node(mat, -1600), side, "ColourMean")
        done.append("ColourMean")
    if wire_own_colour(mat):
        done.append("OwnBaseColor")
    return done


def measure_colour(mat_or_inst, places, report):
    """A material's or an instance's mean colour on the surfaces that draw it (places: (component, slot) pairs; none for
    one no map places), to be written as its ThermalColourMean. One whose colour cannot be measured has -1 (an instance
    must not read its parent's: it is another colour); None when the measuring failed, since nothing was learnt about it.
    Each is reported (COLOUR_LISTS)."""
    path = path_of(mat_or_inst)
    # A terrain's component is no mesh: its material is asked about as one that is on nothing.
    places = [(c, i) for c, i in places if isinstance(c, unreal.MeshComponent)]
    answer, mean, assumed, why = unreal.RsThermalBranchPinLibrary.mean_own_colour(
        mat_or_inst, [c for c, _ in places], [i for _, i in places])
    if answer == unreal.RsColourMeasure.MEASURED:
        if assumed:
            report["colour_assumed"][path] = [round(mean, 4), assumed]
        else:
            report["colour_measured"][path] = round(mean, 4)
        return round(mean, 4)
    if answer == unreal.RsColourMeasure.NOT_MEASURABLE:
        report["colour_unmeasured"][path] = why
        return -1.0
    report["colour_failed"][path] = why
    return None


def same_colour(now, mean):
    """Whether a stored mean colour stands for a measured one."""
    return (now < 0.0) == (mean < 0.0) and abs(now - mean) <= COLOUR_MEAN_STEP


def colour_reported(path, report):
    """Whether this run has already said what became of a material's or an instance's mean colour."""
    return any(path in report[k] for k in COLOUR_LISTS)


def measure_instances(uses, report, changed):
    """measure_colour for each instance once, on all its places (uses: (material, component, slot), the component None for
    one no map places), then the values written (write_instances). One whose measuring failed keeps the value it has. An
    instance the project cannot save reads its parent's value, and is reported as not measured."""
    instances = {}
    for mat, comp, slot in uses:
        if isinstance(mat, unreal.MaterialInstanceConstant):
            places = instances.setdefault(path_of(mat), (mat, []))[1]
            if comp is not None:
                places.append((comp, slot))
    values, measured = {}, 0
    for path, (inst, places) in sorted(instances.items()):
        if colour_reported(path, report):
            continue
        if not is_editable(path):
            report["colour_unmeasured"][path] = "not the project's own content: it reads its parent's value"
            continue
        measured += 1
        if measured % MEASURES_A_COLLECTION == 0:
            unreal.RsThermalBranchPinLibrary.collect_garbage_now()   # each draw leaves an instance and its shader values
        mean = measure_colour(inst, places, report)
        values[path] = (inst, value_of(inst, COLOUR_MEAN_PARAM) if mean is None else mean)
    write_instances(values, COLOUR_MEAN_PARAM, changed, same_colour)


def write_instances(values, name, changed, same=lambda now, value: now == value):
    """Write one of the tool's values on instances (values: path -> (instance, value)), where the one an instance has or
    reads from its parent is another; a changed one's package joins changed.

    NOTE: parents before children, each compared after those above it are written: a child that already reads the wanted
    value from its parent carries none of its own, and would take the parent's new value unseen. For the same reason
    the instances of the same base that this run decided before (an earlier map's) are looked at again."""
    for path, (inst, value) in values.items():
        DECIDED.setdefault((path_of(inst.get_base_material()), name), {})[path] = value
    for base in sorted({path_of(inst.get_base_material()) for inst, _ in values.values()}):
        decided = [(values[p][0] if p in values else EAL.load_asset(p), v) for p, v in DECIDED[(base, name)].items()]
        for inst, value in sorted(decided, key=lambda d: (instances_above(d[0]), path_of(d[0]))):
            if not same(value_of(inst, name), value) and set_scalar(inst, name, value):
                changed.append(inst.get_package())


def instances_above(inst):
    """How many instances stand between an instance and its base material."""
    above, parent = 0, inst.get_editor_property("parent")
    while isinstance(parent, unreal.MaterialInstance):
        above, parent = above + 1, parent.get_editor_property("parent")
    return above


def edit_base(target, column, entry, drawn, places, usage_flags, report):
    """Edit one base material the project can save (or bring an earlier edit up to date): the switch and the thermal
    side, its column, the switched pins' constants cleared, its custom depth set up when it or an instance of it draws
    see-through (drawn: the materials and instances the slots draw), the usage flags its users need; recompiled and
    checked (check_edit), and its mean colour measured on places, the (component, slot) pairs that draw it itself. Fills
    entry; True when the material changed."""
    if is_edited(target):
        target_changed = set_scalar(target, COLUMN_PARAM, column)
        entry.update(column=column)
        entry.setdefault("state", "edited before")   # edited by this run for an earlier map keeps "edited"
        wired = add_missing_pins(target)
        if wired:
            entry.setdefault("pins_added", []).extend(wired)
            target_changed = True
        typed = restore_typed_values(target)
        if typed:
            entry["typed_values_restored"] = typed
            target_changed = True
        coloured = add_missing_colour(target)
        if coloured:
            entry["colour_added"] = coloured
            target_changed = True
        if wire_own_roughness(target):   # after add_missing_colour, which refreshes the call's inputs
            entry["roughness_added"] = True
            target_changed = True
    else:
        entry.update(state="edited", column=column, nodes_added=edit(target, column))
        target_changed = True
    cleared = clear_constant_pins(target)
    if cleared:
        entry["constant_pins_cleared"] = cleared
        target_changed = True
    nearest = nearest_surface_settings(target, any(is_see_through(m) for m in drawn))
    if nearest:
        entry["nearest_surface_set"] = nearest
        target_changed = True
    for flag in sorted(usage_flags):
        if not target.get_editor_property(flag):
            target.set_editor_property(flag, True)
            entry.setdefault("usage_set", []).append(flag)
            target_changed = True
    if is_thin_glass(target) and unreal.RsThermalBranchPinLibrary.thin_translucent_bypasses_switch(target):
        why = unreal.RsThermalBranchPinLibrary.wire_thin_translucent_through_switch(
            target, MARK + " thin glass: black and fully covering in the thermal view")
        if why:
            raise RuntimeError("%s: thin glass whose transmittance cannot be routed through the switch: %s" %
                               (path_of(target), why))
        entry["thin_glass_routed"] = True
        target_changed = True
    MEL.recompile_material(target)
    check_edit(target)
    entry["textures"] = check_instances(target, drawn)
    # After the check: only a material that compiles has a colour to measure. The value is a parameter's default, which
    # a compiled material takes without its shaders compiling again; the recompile passes it on.
    if not colour_reported(path_of(target), report):
        mean = measure_colour(target, places, report)
        if mean is not None and not same_colour(value_of(target, COLOUR_MEAN_PARAM), mean):
            set_scalar(target, COLOUR_MEAN_PARAM, mean)
            MEL.recompile_material(target)
            target_changed = True
    st = MEL.get_statistics(target)
    entry["pixel_instructions"] = st.get_editor_property("num_pixel_shader_instructions")
    entry["samplers"] = st.get_editor_property("num_samplers")
    return target_changed


def put_back_failed_edit(target, entry, error):
    """A material whose edit failed its check (edit_base raised: a failed compile, past the 64-texture limit, a pin the
    switch does not feed) is put back as it was before this run: a copy this run made is deleted, any other material
    read again from its file (nothing is saved before every material of a map is edited). It is refused, by name, with
    the reason; the run goes on."""
    path = path_of(target)
    if entry.get("copied"):
        EAL.delete_asset(path)
        back = "the copy this run made deleted"
    else:
        reloaded, err = unreal.EditorLoadingAndSavingUtils.reload_packages(
            [target.get_package()], unreal.ReloadPackagesInteractionMode.ASSUME_POSITIVE)
        back = "read again from its file" if reloaded else "NOT read again from its file: %s" % err
    for k in ("nodes_added", "pins_added", "typed_values_restored", "colour_added", "roughness_added",
              "constant_pins_cleared",
              "nearest_surface_set", "usage_set",
              "thin_glass_routed", "pixel_instructions", "samplers", "textures", "copy", "copied"):
        entry.pop(k, None)
    entry.update(state="refused", why="its edit failed the check and was put back (%s): %s" % (back, error),
                 put_back=back)
    log("%s: REFUSED, put back (%s): %s" % (path, back, error))


def function_call(mat, function_path):
    """The material's call node of that function, or None."""
    for e in MEL.get_material_expressions(mat):
        if isinstance(e, unreal.MaterialExpressionMaterialFunctionCall):
            f = e.get_editor_property("material_function")
            if f is not None and path_of(f) == function_path:
                return e
    return None


def parameter_node(mat, name):
    """The base material's scalar parameter node of that name, or None."""
    for e in MEL.get_material_expressions(mat):
        if isinstance(e, unreal.MaterialExpressionScalarParameter) and str(e.get_editor_property("parameter_name")) == name:
            return e
    return None


def add_missing_pins(mat):
    """An edited material whose switch call has an input no earlier edit wired (a pin a later switch carries, as
    Opacity): wire that pin through the switch now. Returns the names of the pins wired."""
    sw = function_call(mat, build_mod.P_SWITCH)
    if sw is None:
        return []
    MEL.update_material_function(sw.get_editor_property("material_function"))
    names = [str(n) for n in MEL.get_material_expression_input_names(sw)]
    peers = list(MEL.get_inputs_for_material_expression(mat, sw))
    loose = {n for n, peer in zip(names, peers) if peer is None}
    make = attributes_node(mat)
    if make is None and mat.get_editor_property("use_material_attributes"):
        return []   # edited through a Set node, every pin at once (edit); check_edit names a pin it lacks
    done = []
    for k, (prop, name, default) in enumerate(PINS):
        if "Own" + name in loose:
            wire_pin(mat, sw, make, k, prop, name, default, -1600)
            done.append(name)
    return done


def clear_constant_pins(mat):
    """Clear the "use constant" flag on every switched pin that is wired and has it; the names of the pins cleared.
    NOTE: the material editor sets the flag on every unconnected pin when a material is saved there, and connecting a
    pin from Python leaves it set, so a wired pin can still compile its old constant: the thermal view then draws
    Specular 0.5 and Emissive 0, which decodes as a wrong number. The flag is out of Python's reach; the plugin's
    editor-only library clears it (Thermal/ThermalBranchPins.h)."""
    return [str(p) for p in unreal.RsThermalBranchPinLibrary.clear_constant_on_switched_pins(mat)]


def check_edit(mat):
    """Raise unless the edit is whole: every input of both calls wired, every switched pin fed by the switch and
    compiling it, not its constant, and the material compiled. A call whose function was rebuilt with new input or
    output nodes loses its wires silently, and the material still compiles (seen 2026-12-14); so does a pin that keeps
    its "use constant" flag. A material that does not compile draws the engine's default material, silently in a game;
    its errors are read once its shaders have finished compiling. Call it after the material was recompiled."""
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
    unfed = [str(p) for p in unreal.RsThermalBranchPinLibrary.switched_pins_not_fed_by_switch(mat)]
    if unfed:
        raise RuntimeError("%s: pins %s are not fed by MF_SensorSwitch" % (path_of(mat), unfed))
    if is_thin_glass(mat) and unreal.RsThermalBranchPinLibrary.thin_translucent_bypasses_switch(mat):
        raise RuntimeError("%s: thin glass whose transmittance colour and coverage do not pass the switch: the thermal "
                           "view would see through it, scaled by its colour" % path_of(mat))
    if is_see_through(mat) and (not mat.get_editor_property("allow_translucent_custom_depth_writes")
                                or mat.get_editor_property("opacity_mask_clip_value") != 1.0):
        raise RuntimeError("%s: a see-through material without its custom depth set up (nearest_surface_settings): "
                           "its surfaces would land in draw order in the thermal view" % path_of(mat))
    stuck = [str(p) for p in unreal.RsThermalBranchPinLibrary.switched_pins_drawing_their_constant(mat)]
    if stuck:
        raise RuntimeError("%s: pins %s are fed by MF_SensorSwitch but compile their constant (the 'use constant' "
                           "flag is set): the thermal view would draw a wrong number" % (path_of(mat), stuck))
    errs = [str(e) for e in unreal.RsThermalBranchPinLibrary.compile_errors_when_compiled(mat)]
    if errs:
        raise RuntimeError(compile_failure(mat, errs))


def compile_failure(mat, errs):
    """What to say of a material that does not compile after the edit; one past the texture limit by its count."""
    past = next((m for m in (re.search(r"too many SRVs: (\d+) \(only (\d+) supported\)", e) for e in errs) if m), None)
    if past:
        return ("%s binds %s textures with the thermal side in it, and a shader takes %s: take some of its own out (it would draw "
                "the engine's default material, in every camera)" % (path_of(mat), past.group(1), past.group(2)))
    return "%s does not compile after the edit (it would draw the engine's default material): %s" % (path_of(mat), errs)


def check_instances(target, drawn):
    """Raise when a drawn instance is past the texture limit though its base is not: its static switches can turn on more
    textures. NOTE: only the one that binds the most is compiled to its end here: a city's base has hundreds of instances.
    Returns the most textures a graph of them binds."""
    count = unreal.RsThermalBranchPinLibrary.num_textures_bound
    most, own = target, count(target)
    for path, inst in sorted({path_of(m): m for m in drawn if isinstance(m, unreal.MaterialInstanceConstant)}.items()):
        if inst.get_base_material() == target and count(inst) > count(most):
            most = inst
    if count(most) > own:
        errs = [str(e) for e in unreal.RsThermalBranchPinLibrary.compile_errors_when_compiled(most)]
        if errs:
            raise RuntimeError("its instance " + compile_failure(most, errs))
    return count(most)


def value_of(mat_or_inst, name):
    """What a material or an instance reads for one of the tool's scalar parameters, its own value or its parent's."""
    if isinstance(mat_or_inst, unreal.MaterialInstanceConstant):
        return MEL.get_material_instance_scalar_parameter_value(mat_or_inst, name)
    node = parameter_node(mat_or_inst, name)
    if node is None:
        raise RuntimeError("%s has no %s parameter" % (path_of(mat_or_inst), name))
    return node.get_editor_property("default_value")


def set_scalar(mat_or_inst, name, value):
    """Set one of the tool's scalar parameters; True when the value changed."""
    if value_of(mat_or_inst, name) == float(value):
        return False
    if isinstance(mat_or_inst, unreal.MaterialInstanceConstant):
        # NOTE: not MEL.set_material_instance_scalar_parameter_value: for each value it makes the whole level's render states
        #       again, which on a city of 2,500 instances ended the editor after twelve minutes ("lock free links").
        unreal.RsThermalBranchPinLibrary.set_instance_scalar(mat_or_inst, name, float(value))
    else:
        parameter_node(mat_or_inst, name).set_editor_property("default_value", float(value))
    return True


def slot_column_of(libs, comp, index):
    """The column the libraries' mesh bindings give a component's slot, or None."""
    mesh = None
    for prop in ("static_mesh", "skeletal_mesh_asset", "skinned_asset"):
        try:
            mesh = comp.get_editor_property(prop)
        except Exception:  # noqa: BLE001 - not this component's kind
            continue
        if mesh is not None:
            break
    if mesh is None:
        return None
    names = [str(n) for n in comp.get_material_slot_names()]
    return libs.slot_column(path_of(mesh), names[index] if index < len(names) else "None", index)


def instance_chain(slot, base):
    """A slot's instances, from the slot up to the one whose parent is base."""
    chain, inst = [], slot
    while isinstance(inst, unreal.MaterialInstance):
        chain.append(inst)
        inst = inst.get_editor_property("parent")
    if inst != base:
        raise RuntimeError("%s does not reach %s" % (path_of(slot), path_of(base)))
    return chain


def binding_material_path(binding):
    """The material a library binding names, by path, whether or not it is loaded."""
    m = binding.get_editor_property("material")
    if hasattr(m, "get_path_name"):
        return path_of(m)
    if hasattr(m, "load_synchronous"):
        m = m.load_synchronous()
        return path_of(m) if m is not None else None
    return None


# RS::Thermal::Branch::MaxLibraryTypes: the table has 64 columns, column 0 is a material of no type and the last one
# is heat from use.
MAX_LIBRARY_TYPES = 62


class Libraries:
    """The thermal libraries the project's sensors use: material path -> column per library (1 + the type's index,
    as the sensor reads it), and the bindings to add for a copy."""

    def __init__(self, paths):
        self.libs = []   # (path, asset, [type names])
        self.meshes = {}   # library path -> {mesh path: [(slot name or None, slot index, type name)]}, first entry
        for p in paths or []:
            lib = EAL.load_asset(p)
            if lib is None:
                raise RuntimeError("could not load the library " + p)
            types = [str(t.get_editor_property("type_name")) for t in lib.get_editor_property("types")]
            if len(types) > MAX_LIBRARY_TYPES:
                raise RuntimeError("the library %s has %d types, and the thermal table holds %d"
                                   % (p, len(types), MAX_LIBRARY_TYPES))
            self.libs.append((p, lib, types))
            by_mesh = {}
            for mb in lib.get_editor_property("mesh_bindings"):
                m = mb.get_editor_property("mesh")
                mp = path_of(m) if hasattr(m, "get_path_name") else (
                    path_of(m.load_synchronous()) if hasattr(m, "load_synchronous") and m.load_synchronous() else None)
                if mp is None or mp in by_mesh:   # only the first entry for a mesh is read, as the sensor does
                    continue
                slots = []
                for sb in mb.get_editor_property("slots"):
                    name = str(sb.get_editor_property("slot_name"))
                    slots.append((None if name in ("", "None") else name.lower(), sb.get_editor_property("slot_index"),
                                  str(sb.get_editor_property("type_name"))))
                by_mesh[mp] = slots
            self.meshes[p] = by_mesh

    def slot_column(self, mesh_path, slot_name, slot_index):
        """The column a mesh binding gives one slot (rung 2, before the material bindings: ADR-0022), or None when
        no library's binding of this mesh covers the slot with a type it has. Raise when two libraries disagree."""
        cols = set()
        for p, _, types in self.libs:
            for name, index, t in self.meshes[p].get(mesh_path, []):
                covers = (name == str(slot_name).lower()) if name is not None else (index == slot_index)
                if covers:
                    if t in types:
                        cols.add(1 + types.index(t))
                    break   # the first binding that covers the slot decides
        if len(cols) > 1:
            raise ValueError("the libraries' mesh bindings give it different columns %r" % sorted(cols))
        return cols.pop() if cols else None

    def bound(self, mat_path):
        """[(library path, type name, column)] for each library that binds this material."""
        out = []
        for p, lib, types in self.libs:
            for b in lib.get_editor_property("material_bindings"):
                t = str(b.get_editor_property("type_name"))
                if t in types and binding_material_path(b) == mat_path:
                    out.append((p, t, 1 + types.index(t)))   # the later binding wins, as in BuildReverseMap
        last = {}
        for p, t, c in out:
            last[p] = (p, t, c)
        return list(last.values())

    def column(self, mat_path):
        """The material's column, or raise when two libraries disagree."""
        cols = sorted({c for _, _, c in self.bound(mat_path)})
        if len(cols) > 1:
            raise ValueError("the libraries give it different columns %r" % cols)
        return cols[0] if cols else 0

    def add_binding(self, lib_path, mat, type_name):
        """Bind mat to type_name in the library at lib_path, unless it is already bound. True when it was added."""
        lib = next(l for p, l, _ in self.libs if p == lib_path)
        bindings = list(lib.get_editor_property("material_bindings"))
        if any(binding_material_path(b) == path_of(mat) for b in bindings):
            return False
        b = unreal.MaterialBinding()
        b.set_editor_property("material", mat)
        b.set_editor_property("type_name", type_name)
        bindings.append(b)
        lib.set_editor_property("material_bindings", bindings)
        return True

    def asset(self, lib_path):
        return next(l for p, l, _ in self.libs if p == lib_path)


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


MANIFEST = "manifest.json"


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def new_file(package_name):
    """The file a new package of the project will be saved to (an asset: .uasset)."""
    content = unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_content_dir())
    return os.path.join(content, package_name[len("/Game/"):] + ".uasset")


def backup_and_save(backup_dir, packages, report):
    """Back up, then save, exactly the packages the tool changed (each a unreal.Package under /Game/). The backup
    folder's manifest.json records, per file backed up, the original's sha256 and the sha256 the tool LEFT in it, and
    per file the tool made (no original), the sha256 it left; the restore command (thermal_scene_restore.py) checks
    them all, then puts the first back and deletes the second. Every file is recorded before the save (a made file and
    a left sha256 as null until the save is done), so a save that dies half-way leaves them on record. The first backup
    of a file wins: a later run that changes it again neither copies it again nor records it again, so the backup
    always holds the file as it was before the tool first changed it; a file the tool made is never taken for an
    original. A file on record that was edited since the tool left it is refused, nothing saved: the restore would
    otherwise throw that edit away (restore first, or give a new backup folder). A completed restore retires the
    manifest, so the next run into the same folder backs the files up as they are then."""
    project = unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_dir())
    manifest_path = os.path.join(backup_dir, MANIFEST)
    manifest = {"project": project, "files": {}, "new_files": {}}
    if os.path.isfile(manifest_path):
        with open(manifest_path, "r", encoding="utf-8") as fh:
            manifest = json.load(fh)
        if not isinstance(manifest.get("files"), dict) or not isinstance(manifest.get("new_files"), dict) or \
                not all(isinstance(v, dict) and "left" in v for v in manifest["files"].values()):
            raise RuntimeError("%s is not of this tool's form: give a new backup folder" % manifest_path)

    def write_manifest():
        os.makedirs(backup_dir, exist_ok=True)
        with open(manifest_path, "w", encoding="utf-8") as fh:
            json.dump(manifest, fh, indent=2, sort_keys=True)

    def rel_of(f):
        return os.path.relpath(f, project).replace("\\", "/")

    by_name = {}
    for p in packages:
        by_name[p.get_name()] = p
    files = {}   # package name -> its file, project-relative
    edited = []
    for name in sorted(by_name):
        if not name.startswith("/Game/"):
            raise RuntimeError("refusing to save %s: the tool saves the project's own content only" % name)
        f = disk_file(name)
        rel = files[name] = rel_of(f if f is not None else new_file(name))
        if f is None:
            manifest["new_files"].setdefault(rel, None)
            continue
        if rel in manifest["new_files"]:
            left = manifest["new_files"][rel]
        elif rel in manifest["files"]:
            left = manifest["files"][rel]["left"]
        else:
            dst = os.path.join(backup_dir, rel)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(f, dst)
            if sha256_of(dst) != sha256_of(f):
                raise RuntimeError("the backup of %s differs from the file" % rel)
            manifest["files"][rel] = {"original": sha256_of(f), "left": None}
            report["backed_up"].append(rel)
            continue
        if left is not None and sha256_of(f) != left:
            edited.append(rel)
    if edited:
        raise RuntimeError("edited since this tool left them, so a restore from %s would throw those edits away: %s. "
                           "Restore first (thermal_scene_restore.py), or give a new backup folder" %
                           (backup_dir, edited))
    for name in sorted(by_name):
        if disk_file(name) is None:
            report["new_files"].append(name)
    write_manifest()   # before the save: a save that dies half-way leaves every file on record
    if by_name:
        ok = unreal.EditorLoadingAndSavingUtils.save_packages([by_name[n] for n in sorted(by_name)], False)
        report["saved"] = bool(ok) and report.get("saved", True)
        for name in sorted(by_name):
            rel, f = files[name], disk_file(name)
            sha = sha256_of(f) if f is not None else None
            if rel in manifest["new_files"]:
                manifest["new_files"][rel] = sha
            else:
                manifest["files"][rel]["left"] = sha
        write_manifest()
        if not ok:
            raise RuntimeError("saving failed: %s" % sorted(by_name))
    report["saved_packages"] += sorted(by_name)


def uses_landscape_functions(mat):
    """Whether a base material calls one of the plugin's landscape functions (MF_Thermalize, MF_ThermalEnvT)."""
    for e in MEL.get_material_expressions(mat):
        if isinstance(e, unreal.MaterialExpressionMaterialFunctionCall):
            f = e.get_editor_property("material_function")
            if f is not None and path_of(f) in build_mod.LANDSCAPE_FUNCTIONS:
                return True
    return False


def landscape_materials(actor, comp):
    """Every material a landscape component may draw, as the engine picks them: its own material else its landscape's
    (ULandscapeComponent::GetMaterial), each per-LOD override (the component's; its landscape's where the component has
    no material of its own), and the hole material (the component's own, else its landscape's), which a component with
    holes draws instead (counted whether holes are painted or not: the paint is not read here, so a hole material the
    terrain never draws can still keep it from being called switched). Without repeats; empty entries dropped."""
    out = [comp.get_material(0)]
    out += [o.get_editor_property("material") for o in comp.get_editor_property("per_lod_override_materials")]
    if comp.get_editor_property("override_material") is None:
        out += [o.get_editor_property("material") for o in actor.get_editor_property("per_lod_override_materials")]
    out.append(comp.get_editor_property("override_hole_material") or actor.get_editor_property("landscape_hole_material"))
    seen, kept = set(), []
    for m in out:
        if m is not None and m.get_base_material() is not None and path_of(m) not in seen:
            seen.add(path_of(m))
            kept.append(m)
    return kept


def landscape_uses(world):
    """Every landscape component and each material it may draw (landscape_materials), as (actor, component,
    material)."""
    out = []
    for actor in unreal.GameplayStatics.get_all_actors_of_class(world, unreal.LandscapeProxy):
        for comp in actor.get_components_by_class(unreal.LandscapeComponent):
            out += [(actor, comp, m) for m in landscape_materials(actor, comp)]
    return out


TERRAIN_SWITCHED = ("switched: the terrain draws one value set for each material it draws (a value set per painted layer "
                    "is not in this version)")
TERRAIN_NOT_OWN = ("not the project's own content, and a landscape's material is its components' alone: the tool makes "
                   "no copy for one")


def plain_terrain_uses(world, users):
    """Step 8's ordinary terrain: each landscape component's every material not built on the plugin's landscape
    functions joins users as one slot (index 0) of its base material, edited as a mesh's is (the sensor draws the
    terrain with one value set for each material); one the project cannot edit is left to route_landscapes to
    refuse."""
    prepared = {}
    for actor, comp, mat in landscape_uses(world):
        base = mat.get_base_material()
        bp = path_of(base)
        if bp not in prepared:
            prepared[bp] = uses_landscape_functions(base)
        if not prepared[bp] and is_editable(bp):
            users.setdefault(bp, []).append((actor, comp, 0, mat))


def route_landscapes(world, cfg, report, map_path, changed):
    """Step 8: route each landscape material's own scene reads through MF_ThermalScene, and report the terrain whose
    material took the switch (plain_terrain_uses). Fills report["landscapes"][map_path] = {material path: {"actors",
    "state", "why" or "routed"}}. A material is reported switched only where every terrain that draws it took the
    switch in every material it draws: the sensor leaves out a terrain component one of whose materials carries no
    switch, so such a terrain is named, with the material that keeps it out."""
    out = report["landscapes"].setdefault(map_path, {})
    uses = landscape_uses(world)
    prepared = {}
    for _actor, _comp, mat in uses:
        bp = path_of(mat.get_base_material())
        if bp not in prepared:
            prepared[bp] = uses_landscape_functions(mat.get_base_material())

    def switched(bp):
        state = report["materials"].get(bp, {}).get("state")
        return not prepared[bp] and is_editable(bp) and state in ("edited", "edited before", "would edit")

    # Each terrain (by actor) with an ordinary material: the first of its materials that is not switched, if any.
    blocker = {}
    for actor, _comp, mat in uses:
        bp = path_of(mat.get_base_material())
        name = actor.get_name()
        if any(not prepared[path_of(m.get_base_material())] for a, _, m in uses if a.get_name() == name):
            if not switched(bp) and name not in blocker:
                blocker[name] = bp
    for actor, _comp, mat in uses:
        bp = path_of(mat.get_base_material())
        if bp in out:
            if actor.get_name() not in out[bp]["actors"]:
                out[bp]["actors"].append(actor.get_name())
            continue
        entry = out[bp] = {"actors": [actor.get_name()]}
        base = mat.get_base_material()
        if not prepared[bp]:
            if not is_editable(bp):
                entry.update(state="refused", why=TERRAIN_NOT_OWN)
                continue
            edited = report["materials"].get(bp, {})
            if not switched(bp):
                entry.update(state="refused", why=edited.get("why", "not edited"))
            else:
                entry.update(state=("would be " if edited.get("state") == "would edit" else "") + TERRAIN_SWITCHED)
            continue
        names = {n for n, _ in build_mod.SCENE_READS}
        direct = sorted({str(e.get_editor_property("parameter_name")) for e in MEL.get_material_expressions(base)
                         if isinstance(e, unreal.MaterialExpressionCollectionParameter)
                         and str(e.get_editor_property("parameter_name")) in names})
        if not direct:
            entry.update(state="routed by the functions")
            errs = [str(e) for e in unreal.RsThermalBranchPinLibrary.compile_errors_when_compiled(base)]
            if errs:
                raise RuntimeError("%s does not compile with the routed functions: %s" % (bp, errs))
            continue
        if not is_editable(bp):
            entry.update(state="refused", why="reads %s itself and is not the project's own content" % direct)
            continue
        if cfg.get("dry_run"):
            entry.update(state="would route", reads=direct)
            continue
        entry.update(state="routed", routed=build_mod.route_scene_reads(base))
        MEL.recompile_material(base)
        errs = [str(e) for e in unreal.RsThermalBranchPinLibrary.compile_errors_when_compiled(base)]
        if errs:
            raise RuntimeError("%s does not compile after the routing: %s" % (bp, errs))
        changed.append(base.get_package())
    for bp, entry in out.items():
        held = sorted({"%s (by %s)" % (a, blocker[a]) for a in entry["actors"] if a in blocker and blocker[a] != bp})
        if held and "switched" in entry.get("state", ""):
            entry.update(state="left out", why="a terrain that draws it also draws a material without the switch, so "
                                               "the sensor leaves those components out: %s" % ", ".join(held))


def direct_column(libs, uses, bound_column, entry):
    """The column of a base material: the one its direct uses (slots that draw the material itself, not an instance)
    all agree on, each use's from the mesh binding that covers its slot, else the material's own (bound_column, from
    its material bindings). Two plain materials of one mesh, each bound to its own type through the mesh, would
    otherwise both keep column 0, and one value set would be drawn on both (the sensor keys a slot's values by its
    column). A column decided in an earlier map of this run counts as one more use (entry["direct_column"]). Uses that
    disagree keep the earlier decision, else bound_column, and each use that differs is reported as a clash
    (`slot_column_clashes`, run_map); a use whose mesh bindings disagree is refused there."""
    direct = {entry["direct_column"]} if "direct_column" in entry else set()
    for _actor, comp, i, slot in uses:
        if not isinstance(slot, unreal.Material):
            continue
        try:
            own = slot_column_of(libs, comp, i)
        except ValueError:
            continue
        direct.add(bound_column if own is None else own)
    if len(direct) == 1:
        entry["direct_column"] = direct.pop()
    return entry.get("direct_column", bound_column)


def grass_rebuilt_by_save(world, packages):
    """The landscapes whose package is among those to be saved and that have outdated grass maps now: {name: how
    many}. An editor save of a landscape's package builds its outdated grass maps (ALandscapeProxy::PreSave), so the
    grass every camera sees can change though the tool changed nothing of it (an untouched map saved by the editor alone
    gives the same new grass)."""
    names = {p.get_name() for p in packages}
    out = {}
    for proxy in unreal.GameplayStatics.get_all_actors_of_class(world, unreal.LandscapeProxy):
        if proxy.get_package().get_name() not in names:
            continue
        n = unreal.RsThermalBranchPinLibrary.outdated_grass_maps(proxy)
        if n:
            out[proxy.get_name()] = n
    return out


def run_map(map_path, cfg, libs, report):
    les = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
    if not les.load_level(map_path):
        raise RuntimeError("could not load " + map_path)
    world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
    load_every_actor(world, map_path, report)
    mats = report["materials"]
    changed = []   # the packages this map's edits changed: the only ones saved
    actor_files = set()   # the actors whose files it saves (a dry run: would save), by name
    users = {}     # base material path -> [(actor, comp, slot, slot material)]
    not_drawn = report["not_drawn"].setdefault(map_path, [])
    walked = tag_not_surfaces(world, cfg, report, map_path, mesh_components(world, not_drawn), changed)
    if not_drawn:
        log("%s: %d mesh component(s) the game does not draw as placed (hidden in game, or not visible) are skipped" %
            (map_path, len(not_drawn)))
    for item in report["not_surfaces"].get(map_path, []):
        if item["state"] in ("would tag", "tagged"):
            actor_files.add(item["component"].split(".")[0])
    for actor, comp in walked:
        slots = drawn_slots(comp)
        # A component every slot of which is sky or light-like is not a surface (Thermal/ThermalNonSurface.h): the
        # thermal picture never draws it, so its materials are not edited for it. An empty slot is a surface. A slot
        # no section draws is not judged, by the sensor nor here.
        if slots and all(s is not None and slot_kind(s) != "surface" for _, s in slots):
            continue
        for i, slot in slots:
            if slot is None:
                continue
            base = slot.get_base_material()
            users.setdefault(path_of(base), []).append((actor, comp, i, slot))
    plain_terrain_uses(world, users)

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
        try:
            bound_column = libs.column(base_path)
        except ValueError as e:
            entry.update(state="refused", why=str(e))
            continue
        column = direct_column(libs, uses, bound_column, entry)
        target_path, copy_types, chains = base_path, [], []
        if not is_editable(base_path):
            # A slot that must point at a copy: refused, by name, where that change would not be kept.
            kept = []
            for use in uses:
                lost = slot_change_lost(use[0], use[1])
                if lost:
                    entry.setdefault("refused_slots", []).append("%s.%s[%d]: %s" % (use[0].get_name(), use[1].get_name(),
                                                                                    use[2], lost))
                else:
                    kept.append(use)
            uses = kept
            if not uses:
                entry.update(state="refused", why="every slot that draws it would have to point at a copy, and none "
                                                  "would keep it (refused_slots)")
                continue
            # A slot that draws an instance: its parent chain up to the original. The project's own instances in it
            # (at the slot's end) keep their place; each instance the project cannot edit (an engine's or another
            # plugin's) is copied too, the copies chained onto the copy of the original.
            chains = [instance_chain(s, base) for _, _, _, s in uses if not isinstance(s, unreal.Material)]
            bad = sorted({path_of(i) for c in chains for i in c if is_editable(path_of(i))
                          and not isinstance(i, unreal.MaterialInstanceConstant)})
            bad += sorted({path_of(i) for c in chains for k, i in enumerate(c)
                           if not is_editable(path_of(i)) and any(is_editable(path_of(j)) for j in c[k + 1:])})
            if bad:
                entry.update(state="refused", why="an instance chain the tool cannot copy or save: %s" % bad)
                continue
            # The copy must keep the original's library type, in every library that binds it; so must each copied
            # instance.
            copy_types = libs.bound(base_path)
            for c in chains:
                for i in c:
                    if not is_editable(path_of(i)):
                        copy_types += libs.bound(path_of(i))
            unsaved = [p for p, _, _ in copy_types if not is_editable(p)]
            if unsaved:
                entry.update(state="refused", why="a library that binds it is not the project's own content, so the "
                                                  "copy's binding cannot be saved: %s" % unsaved)
                continue
            target_path = cfg["copy_folder"] + "/" + copy_name(base_path)
            if cfg.get("dry_run"):
                # Each slot that draws the original or an instance the project cannot edit would point at a copy.
                files = {a.get_name() for a, _, _, sl in uses if not is_editable(path_of(sl))}
                actor_files.update(files)
                entry["would_repoint_actors"] = len(files)
            if not EAL.does_asset_exist(target_path):
                if cfg.get("dry_run"):
                    entry.update(state="would copy", copy=target_path, column=column)
                    continue
                if EAL.duplicate_asset(base_path, target_path) is None:
                    entry.update(state="refused", why="could not copy to " + target_path)
                    continue
                entry["copied"] = True
            entry["copy"] = target_path
        target = EAL.load_asset(target_path)
        if cfg.get("dry_run"):
            entry.update(state="would edit", column=column)
            continue
        unreal.RsThermalBranchPinLibrary.collect_garbage_now()   # between materials: the editor's handles do not run out on a city
        try:
            target_changed = edit_base(target, column, entry, [sl for _, _, _, sl in uses],
                                       [(c, i) for _, c, i, sl in uses if isinstance(sl, unreal.Material)],
                                       {usage_needed(c) for _, c, _, _ in uses} - {None}, report)
        except Exception as e:  # noqa: BLE001 - the material is refused by name, the run goes on
            put_back_failed_edit(target, entry, e)
            continue
        if target_changed:
            changed.append(target.get_package())
        # The copies of the instances the project cannot edit, chained onto the copy of the original; the project's
        # own instance nearest to the original takes the top copy as its parent. new_slot: what a slot draws now.
        copy_of = {base_path: target}
        new_slot = {}
        for (actor, comp, i, slot), chain in zip([u for u in uses if not isinstance(u[3], unreal.Material)], chains):
            above = target
            for inst in reversed(chain):   # from the original's child down to the slot
                ip = path_of(inst)
                if is_editable(ip):
                    if inst.get_editor_property("parent") != above:
                        MEL.set_material_instance_parent(inst, above)
                        MEL.update_material_instance(inst)
                        changed.append(inst.get_package())
                        entry.setdefault("reparented", []).append(ip)
                    above = inst
                    continue
                if ip not in copy_of:
                    cp = cfg["copy_folder"] + "/" + copy_name(ip)
                    if not EAL.does_asset_exist(cp):
                        if EAL.duplicate_asset(ip, cp) is None:
                            raise RuntimeError("could not copy %s to %s" % (ip, cp))
                        entry.setdefault("copied_instances", []).append(cp)
                    c = EAL.load_asset(cp)
                    if c.get_editor_property("parent") != above:
                        MEL.set_material_instance_parent(c, above)
                        MEL.update_material_instance(c)
                        changed.append(c.get_package())
                    copy_of[ip] = c
                above = copy_of[ip]
            new_slot[(actor, comp, i)] = above
        for (actor, comp, i, slot) in uses:
            if isinstance(slot, unreal.Material):
                new_slot[(actor, comp, i)] = target
        # The copies' library bindings: the original's type, in each library that binds the original.
        for orig_path, cpy in copy_of.items():
            for lib_path, type_name, _ in libs.bound(orig_path):
                if libs.add_binding(lib_path, cpy, type_name):
                    entry.setdefault("bindings_added", []).append([lib_path, path_of(cpy), type_name])
                    changed.append(libs.asset(lib_path).get_package())
        # Instances bound to a type of their own carry their column as an override: by the mesh binding that covers
        # their slot, else by a material binding of the instance. One instance in two slots of different columns
        # cannot carry both: the first is kept, and the clash reported.
        own_of, own_columns = {}, {}
        for (actor, comp, i, _slot) in uses:
            slot = new_slot.get((actor, comp, i), _slot)
            sp = path_of(slot)
            try:
                own = slot_column_of(libs, comp, i)
                if own is None and isinstance(slot, unreal.MaterialInstanceConstant) and libs.bound(sp):
                    own = libs.column(sp)
                if own is None and isinstance(slot, unreal.MaterialInstanceConstant) and column != bound_column:
                    own = bound_column   # its base took its direct uses' column: it keeps the one it read before
                if own is None and isinstance(slot, unreal.Material):
                    own = bound_column   # a direct use with no mesh binding reads the material's own type
                if own is None:
                    continue   # no binding of its own: it reads its parent's column
            except ValueError as e:
                entry.setdefault("instances_refused", []).append([sp, str(e)])
                continue
            if sp in own_of and own_of[sp] != own:
                entry.setdefault("slot_column_clashes", []).append([sp, own_of[sp], own])
                continue
            own_of[sp] = own
            if not isinstance(slot, unreal.MaterialInstanceConstant):
                if own != column:
                    entry.setdefault("slot_column_clashes", []).append([sp, column, own])
                continue
            if not is_editable(sp):
                entry.setdefault("instances_refused", []).append([sp, "not the project's own content"])
                continue
            entry.setdefault("instance_columns", {})[sp] = own
            own_columns[sp] = (slot, own)
        write_instances(own_columns, COLUMN_PARAM, changed)
        measure_instances([(new_slot.get((a, c, i), sl), c, i) for a, c, i, sl in uses], report, changed)
        # A see-through instance: its opacity mask clip value at 1, so only the thermal view writes its custom depth.
        for (actor, comp, i, _slot) in uses:
            inst = new_slot.get((actor, comp, i), _slot)
            if isinstance(inst, unreal.MaterialInstanceConstant) and is_see_through(inst):
                if not is_editable(path_of(inst)):
                    raise RuntimeError("%s: a see-through instance the tool cannot save" % path_of(inst))
                if instance_nearest_surface(inst):
                    entry.setdefault("nearest_surface_instances", []).append(path_of(inst))
                    changed.append(inst.get_package())
                if not inst.get_base_material().get_editor_property("allow_translucent_custom_depth_writes"):
                    raise RuntimeError("%s: its base does not allow custom depth writes" % path_of(inst))
        # Point this map's slots at the copies: a slot that drew the original or an instance the project cannot edit.
        if target_path != base_path:
            for actor, comp, i, slot in uses:
                if new_slot[(actor, comp, i)] == slot:
                    continue   # a project instance, now over the copy
                actor.modify()
                comp.modify()
                comp.set_material(i, new_slot[(actor, comp, i)])
                changed.append(actor.get_package())
                actor_files.add(actor.get_name())
                entry["repointed_slots"] = entry.get("repointed_slots", 0) + 1
    route_landscapes(world, cfg, report, map_path, changed)
    report["actor_files"][map_path] = len(actor_files)
    if not cfg.get("dry_run"):
        grass = grass_rebuilt_by_save(world, changed)
        if grass:
            report["grass_rebuilt_by_save"][map_path] = grass
            log("%s: saving it rebuilds the outdated grass maps of %s (the engine does so at every editor save): the "
                "landscape grass every camera sees may change, though the tool did not touch it" %
                (map_path, ", ".join("%s (%d)" % kv for kv in sorted(grass.items()))))
        backup_and_save(cfg["backup_dir"], changed, report)
    # What the map still draws without a switch, after the edits.
    unswitched = set()
    for _, comp in mesh_components(world):
        for _, slot in drawn_slots(comp):
            if slot is not None and not has_switch(slot):
                unswitched.add(path_of(slot))
    for _, _, mat in landscape_uses(world):
        if not has_switch(mat) and not uses_landscape_functions(mat.get_base_material()):
            unswitched.add(path_of(mat))
    report["unswitched"][map_path] = sorted(unswitched)


def swept_materials(cfg):
    """Step 9's materials: those `materials` names and every material or instance under the folders `folders` names
    (their subfolders too), by path."""
    out = set(p.split(".")[0] for p in (cfg.get("materials") or []))
    for folder in cfg.get("folders") or []:
        if not EAL.does_directory_exist(folder):
            raise RuntimeError("no folder " + folder)
        for a in EAL.list_assets(folder, recursive=True, include_folder=False):
            obj = EAL.load_asset(a.split(".")[0])
            if isinstance(obj, (unreal.Material, unreal.MaterialInstanceConstant)):
                out.add(path_of(obj))
    return sorted(out)


def run_sweep(cfg, libs, report):
    """Step 9: the materials no map places, which the game puts on objects at run time, edited as a map's are. A
    material's base is edited (or brought up to date) with its column; an instance bound to a type of its own carries
    its column, and a see-through one its opacity mask clip value. Refused, with the reason, per material: a base the
    tool refuses anyway, and a base the project cannot edit (the game names the material by its own path, so no copy
    can stand in for it). The usage flags are not set here (the components that will draw it are not known): a
    component that needs one leaves it out of the thermal picture, named in the sensor's left-out list. Reported
    under `swept`: material path -> "switched", "would edit" or "refused: why"."""
    paths = swept_materials(cfg)
    swept = report["swept"]
    by_base = {}
    for p in paths:
        m = EAL.load_asset(p)
        if not isinstance(m, (unreal.Material, unreal.MaterialInstanceConstant)):
            swept[p] = "refused: not a material or a material instance"
            continue
        by_base.setdefault(path_of(m.get_base_material()), []).append(m)
    changed = []
    for base_path, mats in sorted(by_base.items()):
        names = [path_of(m) for m in mats]
        base = EAL.load_asset(base_path)
        why = refusal(base)
        if not why and not is_editable(base_path):
            why = ("not the project's own content (the game names the material by its own path, so no copy can stand "
                   "in for it)")
        column = bound_column = 0
        if not why:
            try:
                bound_column = libs.column(base_path)
                # A column its direct uses in a map gave it in this run stands (direct_column).
                column = report["materials"].get(base_path, {}).get("direct_column", bound_column)
            except ValueError as e:
                why = str(e)
        if why:
            swept.update({n: "refused: " + why for n in names})
            continue
        if cfg.get("dry_run"):
            swept.update({n: "would edit" for n in names})
            continue
        entry = report["materials"].setdefault(base_path, {"maps": [], "slots": 0})
        entry.setdefault("swept", []).extend(names)
        unreal.RsThermalBranchPinLibrary.collect_garbage_now()   # between materials, as in run_map
        try:
            if edit_base(base, column, entry, mats, [], set(), report):
                changed.append(base.get_package())
        except Exception as e:  # noqa: BLE001 - the material is refused by name, the run goes on
            put_back_failed_edit(base, entry, e)
            swept.update({n: "refused: " + entry["why"] for n in names})
            continue
        own_columns = {}
        for m in mats:
            mp = path_of(m)
            if isinstance(m, unreal.MaterialInstanceConstant):
                if not is_editable(mp) and (libs.bound(mp) or is_see_through(m) or column != bound_column):
                    swept[mp] = "refused: an instance that needs a value of its own, and not the project's own content"
                    continue
                own = bound_column if column != bound_column else None   # it keeps the column it read before
                if libs.bound(mp):
                    try:
                        own = libs.column(mp)
                    except ValueError as e:
                        swept[mp] = "refused: " + str(e)
                        continue
                if own is not None:
                    entry.setdefault("instance_columns", {})[mp] = own
                    own_columns[mp] = (m, own)
                if is_see_through(m) and instance_nearest_surface(m):
                    entry.setdefault("nearest_surface_instances", []).append(mp)
                    changed.append(m.get_package())
            swept[mp] = "switched"
        write_instances(own_columns, COLUMN_PARAM, changed)
        measure_instances([(m, None, 0) for m in mats], report, changed)
    if changed:
        backup_and_save(cfg["backup_dir"], changed, report)


def new_report():
    """The report's empty form."""
    return {"maps": [], "materials": {}, "components": {}, "backed_up": [], "new_files": [], "saved_packages": [],
            "unswitched": {}, "landscapes": {}, "swept": {}, "grass_rebuilt_by_save": {}, "partitioned": {},
            "not_drawn": {}, "not_surfaces": {}, "actor_files": {}, **{k: {} for k in COLOUR_LISTS}}


def run(cfg, report):
    """Run the tool on cfg, filling report (new_report) as it goes, so that a run that dies leaves what it did."""
    DECIDED.clear()
    report["maps"] = cfg.get("maps") or []
    if cfg.get("build"):
        report["build"] = build_mod.build()
    libs = Libraries(cfg.get("libraries"))
    report["libraries"] = [p for p, _, _ in libs.libs]
    for m in cfg.get("maps") or []:
        run_map(m, cfg, libs, report)
    run_sweep(cfg, libs, report)
    report["summary"] = {s: sorted(p for p, e in report["materials"].items() if e.get("state") == s)
                         for s in sorted({e.get("state") for e in report["materials"].values()})}
    for p, e in sorted(report["materials"].items()):
        log("%-60s %s%s" % (p, e.get("state"), (" (%s)" % e["why"]) if "why" in e else ""))
    for m, ls in sorted(report["landscapes"].items()):
        for p, e in sorted(ls.items()):
            log("%s landscape %s: %s%s" % (m, p, e["state"], (" (%s)" % e["why"]) if "why" in e else ""))
    for p, state in sorted(report["swept"].items()):
        log("swept %s: %s" % (p, state))
    if any(report[k] for k in COLOUR_LISTS):
        log("mean colour: %d material(s) and instance(s) measured, %d more with something averaged or tried, %d that cannot "
            "be measured, %d whose measuring failed (value kept); %s name them" %
            (*(len(report[k]) for k in COLOUR_LISTS), ", ".join(COLOUR_LISTS)))
    for m, us in sorted(report["unswitched"].items()):
        log("%s draws %d material(s) with no switch%s" % (m, len(us), (": " + ", ".join(us)) if us else ""))


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    result = new_report()   # written whatever happens: what the run did up to an exception included
    try:
        with open(os.path.join(OUT_DIR, "scene_config.json"), "r", encoding="utf-8") as fh:
            cfg = json.load(fh)
        run(cfg, result)
        result["status"] = "ok"
    except Exception:  # noqa: BLE001 - reported in the result file
        result.update(status="error", traceback=traceback.format_exc())
        unreal.log_error("[THERMAL-SCENE] FAILED:\n" + result["traceback"])
    try:
        result["log"] = LOG + build_mod.LOG
        with open(os.path.join(OUT_DIR, "scene_result.json"), "w", encoding="utf-8") as fh:
            json.dump(result, fh, indent=2, default=str)
        unreal.log("[THERMAL-SCENE] DONE status=%s" % result["status"])
    finally:
        unreal.SystemLibrary.quit_editor()


if __name__ == "__main__":
    main()
