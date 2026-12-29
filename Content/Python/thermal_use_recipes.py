"""thermal_use_recipes.py: make the plugin's asset of recipes for objects in use (RS ADR-0062).

    UnrealEditor.exe <Project.uproject> -unattended -RenderOffscreen "-ExecCmds=py <this file>"

It writes /RealisticSensors/SensorPresets/Thermal/Use/DA_ThermalUseRecipes with Car and ElectricCar, from the figures below. A
project's own recipes do not belong here: make a Data Asset of the class ThermalUseRecipes and name it as UseRecipes under
[/Script/RealisticSensors.ThermalWorldSubsystem]. make_recipe() writes the same dictionaries into any such asset.

A figure changed here is changed in the test RealisticSensors.Thermal.Use.Recipes and in the guide's table too.
"""
import unreal

ASSET = "/RealisticSensors/SensorPresets/Thermal/Use/DA_ThermalUseRecipes"

# Rises above the same surface of an unused car, in degrees C at standing, 40 km/h and 110 km/h, whether the spot needs the
# engine, and minutes: the engine's warmth to warm and to cool, the surface behind it to warm and to cool.
LAWS = {
    "bonnet_rear":     ((24.0, 10.0, 6.0), True, (10.0, 60.0), (2.0, 2.0)),
    "bonnet":          ((12.0, 5.0, 3.0), True, (10.0, 60.0), (2.0, 2.0)),
    "grille":          ((18.0, 18.0, 18.0), True, (6.0, 20.0), (0.5, 0.5)),
    "tyre":            ((0.0, 12.0, 22.0), False, (0.0, 0.0), (6.0, 20.0)),
    "wheel":           ((0.0, 25.0, 15.0), False, (0.0, 0.0), (6.0, 20.0)),
    "exhaust_tip":     ((25.0, 30.0, 50.0), True, (4.0, 8.0), (0.0, 0.0)),
    "underbody":       ((25.0, 25.0, 25.0), True, (4.0, 10.0), (0.0, 0.0)),
    "electric_wheel":  ((0.0, 10.0, 6.0), False, (0.0, 0.0), (6.0, 20.0)),
    "electric_bonnet": ((2.0, 1.0, 1.0), True, (10.0, 60.0), (2.0, 2.0)),
}

NOTE = """An ordinary passenger car: rises above the same surface of an unused car, measured on parked and idling cars, on tyres on a test \
drum and on silencers in a hall. One car differs from another by half of any of them.

Sources
- Bonnet after parking, wheels, exhaust tips: thermal videos of 8 cars, arXiv 1804.10805, figures 3 and 4.
- Tyres, 10 to 24 C and 6 to 7 min: two theses of Chalmers University on rolling resistance, inner surface (odr.chalmers.se, \
bitstreams 121c94c2 and 88b7fc7d); T = 0.9 air + 0.33 km/h: Geosci. Model Dev. 9, 547 (2016), equation 14.
- Silencer and its 3 to 6 min: SAE 2006-01-1167, figure 11. Underbody, 20 to 44 C: Geosci. Model Dev. 9, 547, equation 19.

Placeholders, no measurement found: every engine warm-up time but the exhaust's and the underbody's; the cooling of the bonnet and \
the grille; the grille's own lag; how fast a wheel centre warms; the electric car's bonnet.

Inferred, the sources give a direction and no number: the bonnet's rises while driving and its surface's 2 minutes; the grille's \
rise, the standing one too; every rise at motorway speed but the tyre's; the electric car's wheel centre (one source, about its \
brakes alone). That the rest of the bonnet rises half as far as the patch at its rear is by eye.

The guessed places are the proportions of an ordinary car of today (4.5 m long, 1.8 m wide, 1.5 m high, wheels 0.65 m across), read \
off a few side views and, for the grille, three front views, not a standard."""

# A thin box for each part, and spots that reach well above and below it: how high a bonnet lies differs from car to car, and a
# part a model names by a mesh is a sheet of metal.
NOT_A_PART = ("camera", "sensor")
HOOD = dict(name="hood", words=("hood", "bonnet"), not_words=NOT_A_PART, at=(0.15, 0.5, 0.62), half=(0.14, 0.42, 0.08))
BONNET = dict(name="bonnet", size=(1.0, 1.0, 3.0), shape="BOX", soft=0.4)
TYRE = dict(name="tyre", law="tyre", size=(1.08, 1.08, 1.1), shape="CYLINDER", soft=0.06, hollow=0.60)
WHEEL = dict(name="wheel", size=(0.70, 0.70, 2.0), shape="CYLINDER", soft=0.5)
WHEELS = dict(name="wheel", wheels=True, words=("wheel", "tire", "tyre"), not_words=("steer", "arch", "well", "house", "base"))

RECIPES = [
    dict(name="Car", for_labels=("Car",), note=NOTE, parts=[
        dict(HOOD, spots=[
            dict(BONNET, law="bonnet"),
            # Its soft edge is wide: it stands out from the bonnet's own warmth over about a third of the width. Upright and
            # tall, so that a high bonnet is as warm as a low one.
            dict(name="bonnet_rear", law="bonnet_rear", place=(-0.06 / 0.14, -0.10 / 0.42, -0.02 / 0.08),
                 size=(0.11 / 0.14, 0.29 / 0.42, 6.25), shape="CYLINDER", soft=0.9)]),
        # Between the headlights, not on the bumper. Read off front views of two saloons and an off-roader: the grille's middle at
        # 0.38, 0.42 and 0.48 of the height, half as high as 0.05 to 0.07 of it, half as wide as 0.17 to 0.19 of the width. The
        # spot reaches beyond it and is half as warm at about the grille's edge: on a car whose grille lies elsewhere, or that has
        # none, no straight line is drawn across the bumper.
        dict(name="grille", words=("grille", "grill", "radiator"), not_words=NOT_A_PART, at=(0.02, 0.5, 0.43), half=(0.0125, 0.18, 0.06),
             spots=[dict(name="grille", law="grille", size=(8.0, 1.7, 2.2), shape="BOX", soft=0.8)]),
        # On the left at the rear: where a pipe sits differs from car to car, and most models do not say.
        dict(name="exhaust", words=("exhaust", "tailpipe"), not_words=NOT_A_PART, at=(0.995, 0.22, 0.19), half=(0.015, 0.025, 0.025),
             spots=[dict(name="exhaust_tip", law="exhaust_tip", size=(3.0, 2.8, 2.8), shape="ELLIPSOID", soft=0.7)]),
        dict(name="underbody", words=("underbody", "undercarriage"), not_words=NOT_A_PART, at=(0.5, 0.5, 0.12), half=(0.40, 0.32, 0.02),
             spots=[dict(name="underbody", law="underbody", size=(1.0, 1.0, 4.0), shape="BOX", soft=0.4)]),
        # The tyre's spot is a little wider than the tyre, so that its tread lies inside the soft edge; its bore is the wheel's
        # own part, whose spot is twice the tyre's width: the hub's face lies well inside its soft edge.
        dict(WHEELS, spots=[TYRE, dict(WHEEL, law="wheel")])]),
    dict(name="ElectricCar", note="A battery car: tyres, brakes and a faint bonnet. Figures and sources: the note of Car.", parts=[
        dict(HOOD, spots=[dict(BONNET, law="electric_bonnet")]),
        dict(WHEELS, spots=[TYRE, dict(WHEEL, law="electric_wheel")])]),
]


def make_spot(spec):
    """One warm spot of a part, from a dictionary: its law by name (LAWS) or as such a tuple."""
    law = spec["law"]
    rises, needs_engine, engine_min, surface_min = LAWS[law] if isinstance(law, str) else law
    spot = unreal.ThermalUseRecipeSpot()
    values = {
        "name": spec["name"], "place": unreal.Vector(*spec.get("place", (0.0, 0.0, 0.0))), "half_size": unreal.Vector(*spec["size"]),
        "shape": getattr(unreal.ThermalUseShape, spec["shape"]), "soft_edge": spec.get("soft", 0.0), "hollow": spec.get("hollow", 0.0),
        "rise_standing_c": rises[0], "rise_town_c": rises[1], "rise_motorway_c": rises[2], "needs_engine": needs_engine,
        "engine_warm_s": 60.0 * engine_min[0], "engine_cool_s": 60.0 * engine_min[1],
        "lag_up_s": 60.0 * surface_min[0], "lag_down_s": 60.0 * surface_min[1],
    }
    if "turn" in spec:
        roll, pitch, yaw = spec["turn"]
        values["turn"] = unreal.Rotator(roll=roll, pitch=pitch, yaw=yaw)
    if "picture" in spec:
        values["picture"] = unreal.load_asset(spec["picture"])
        if values["picture"] is None:
            raise RuntimeError("no picture %s" % spec["picture"])
        values["picture_lay"] = getattr(unreal.ThermalPictureLay, spec.get("lay", "FLAT"))
    for name, value in values.items():
        spot.set_editor_property(name, value)
    return spot


def make_recipe(spec):
    """One recipe, from a dictionary as those in RECIPES."""
    parts = []
    for p in spec["parts"]:
        part = unreal.ThermalUsePart()
        part.set_editor_property("name", p["name"])
        part.set_editor_property("kind", unreal.ThermalUsePartKind.WHEELS if p.get("wheels") else unreal.ThermalUsePartKind.PART)
        part.set_editor_property("words", list(p.get("words", ())))
        part.set_editor_property("not_words", list(p.get("not_words", ())))
        part.set_editor_property("guess", p.get("guess", True))
        part.set_editor_property("guess_place", unreal.Vector(*p.get("at", (0.5, 0.5, 0.5))))
        part.set_editor_property("guess_half_size", unreal.Vector(*p.get("half", (0.5, 0.5, 0.5))))
        part.set_editor_property("spots", [make_spot(s) for s in p["spots"]])
        parts.append(part)
    recipe = unreal.ThermalUseRecipe()
    recipe.set_editor_property("name", spec["name"])
    recipe.set_editor_property("for_labels", list(spec.get("for_labels", ())))
    recipe.set_editor_property("note", spec.get("note", ""))
    recipe.set_editor_property("parts", parts)
    return recipe


def write_asset(path, recipes):
    """Make the asset, or write its recipes over, and save it."""
    asset = unreal.load_asset(path) if unreal.EditorAssetLibrary.does_asset_exist(path) else None
    if asset is None:
        factory = unreal.DataAssetFactory()
        factory.set_editor_property("data_asset_class", unreal.ThermalUseRecipes)
        folder, name = path.rsplit("/", 1)
        asset = unreal.AssetToolsHelpers.get_asset_tools().create_asset(name, folder, unreal.ThermalUseRecipes, factory)
    asset.set_editor_property("recipes", [make_recipe(r) for r in recipes])
    if not unreal.EditorAssetLibrary.save_asset(path, only_if_is_dirty=False):
        raise RuntimeError("could not save %s" % path)
    unreal.log("thermal_use_recipes: %s holds %s" % (path, ", ".join(r["name"] for r in recipes)))


if __name__ == "__main__":
    try:
        write_asset(ASSET, RECIPES)
    finally:
        unreal.SystemLibrary.quit_editor()
