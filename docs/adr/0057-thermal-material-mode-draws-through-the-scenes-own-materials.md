# 0057 — Thermal material mode draws through the scene's own materials

> **Status: Accepted 2026-12-21 — the owner's decisions in the testbed's design for the thermal camera's drawing
> (the thermal camera takes the shape of things from the scene itself), the switch-over accepted on 2026-12-21
> (UTC).** Replaces ADR-0055. The wording below is the building session's; where a choice was the building session's
> and not the owner's it says so.

## In plain terms

Material mode used to give every mesh one thermal material for its picture and put the mesh's own material back
after it (the swap). That one material knew nothing of the mesh's own material, so the thermal picture lost what
the own material gives a mesh: a leaf card's holes, which side of a surface is drawn, the sway of leaves in the wind.
ADR-0055 patched that with a second picture, of distances, taken with the scene's own materials, and a check of every
thermal pixel against it. The patch had its own limits (a material that pushes its depth, a mesh that moves in the
wind) and cost a render per frame.

Now each of the scene's own materials carries a **switch** and a **thermal side**, put there once by a scene tool.
In the thermal camera's own view the switch draws the thermal side; every other camera and the main view draw the
material as before. The thermal picture is drawn by the scene's own materials, so it has every surface where the
other cameras have it. Nothing is swapped, and the distance picture and its check are gone.

Words used here. **Material mode** is the thermal sensor's `Config.SourceMode = Material` (README_Thermal, "Material
Mode"). The **switch** is `MF_SensorSwitch`, the **thermal side** `MF_ThermalSide`: material functions the plugin
builds (`Content/Python/thermal_scene_build.py`). The **scene tool** is `Content/Python/thermal_scene_prepare.py`.
A **value set** is one set of thermal values (emissivity, absorptivity, level, sun gain, sky view, pattern mean,
heat sources): an actor's own, a class's, a library type's or the ambient one. A **row** is the number a drawn
component carries; a **column** is the number a material carries (its library type). The **tables** are what the
thermal side reads: the index (row, column) to a value set's line, and the lines themselves; one picture holds both since 2026-12-28
(two before), for a material may bind 64 textures and a city's took 66.

## Context

- The swap set every visible mesh's materials before each thermal capture and put them back after it. Each set
  re-created the mesh's render state; on a small scene that took Lumen's cached lighting from a colour camera in the
  same world (measured on 2026-12-13: the colour picture's mean fell by 5 to 7 levels of 255). With the engine's
  simple asset manager it used up the engine's lock-free handles on a large scene.
- ADR-0055's check repaired the shape but not everything: a material that pushes its depth needed an allowance, a
  mesh that moves in the wind needed a hold, and the hold could not reach every kind of mesh.
- The new way was built beside the old one under a working name and a launch switch, measured on every test scene and
  on three large outside scenes, and compared picture for picture with a reference recorded on the plugin's release
  branch. Every difference fell under one of the nine points below.

## Decision

1. **Material mode draws through the scene's own materials** (owner). A material that carries the switch draws its
   thermal side in a view whose post-process user flags have the plugin's bit set (`URsThermalBranchSettings`
   `ViewUserFlagBit`, 7); the thermal camera sets it for its own view and no other camera does. The thermal side
   reads its values from the tables, by the component's row (custom primitive data slot `RowSlot`, 35) and the
   material's column (`ThermalColumn`). The rows belong to the world and are shared by every material-mode sensor of
   it; they are worked out again only when the world changes.
2. **A project is prepared once, with the scene tool** (owner). It edits each material a map draws, copies what the
   project cannot edit, sets the usage flags, and backs up every file before it saves it; `thermal_scene_restore.py`
   undoes it. A material that was not prepared is never drawn in its own look: every component that draws it is left
   out of the thermal picture (what is behind shows), a Warning names the first ones, and the RPC
   `get_thermal_left_out` lists them all. Stencil mode needs no preparation and is not changed.
3. **The swap is deleted** (owner), and with it what existed only for it: the distance picture and its check, with
   their five console variables (`rs.Thermal.TrueDepth`, `.AbsTolCm`, `.RelTol`, `.HoldMovingMeshes`,
   `.DepthShiftAllowanceCm`); the twin pass instances for see-through and depth-shifting slots; the automatic hold of
   moving meshes for the distance picture; the camera base's hook for a sensor that made its first-frame shader rounds
   itself; the timing report's swap stages and counts. Each went in a commit of its own, its tests with it.
4. **The setting that holds the world's vertex movement off stays** (owner): `Config.bDisableWorldPositionOffset`
   and `UVertexMotionHoldSubsystem` (ADR-0055 introduced them). Only their description changes: they are for
   pictures in which leaves and grass stand still in every camera; a leaf no longer needs them to be drawn.
5. **The value holders stay** (owner): each value set is still held in a dynamic instance of `M_ThermalPass`, which
   is never drawn; its values are copied into the set's line of the tables. Replacing them is a clean-up of its own.
6. **The name.** The new way takes the name "material mode"; the launch switch and the test switch that selected it
   are deleted. A saved asset that stored the working name loads as `Material` (an enum value redirect in
   `Config/DefaultRealisticSensors.ini`: data tolerance, not an alias); the RPC refuses any enum name reached only
   through such a redirect (building session's choice: for every enum, not this one alone). No public text uses the
   working name: log lines say `ThermalSensor[material]`, the timing stages are `scene_check`, `resolve_rows` and
   `write_table`, the scene tools are named `thermal_scene_*`. C++ identifiers, source file names and asset names
   keep it (building session's choice: renaming an asset can break every prepared project).
7. **The settings file says how the picture was drawn**: a material-mode sensor's `sensor_config.json` carries
   `thermal_config.thermal_draw = "scene_materials"`; a recording made before has no such key, and stencil mode's file
   is unchanged.
8. **No material-mode picture without a graphics card.** Under `-nullrhi` the tables have no render resource: the
   sensor logs an Error and draws nothing. Unit tests that need a material-mode capture run only with a renderer, or
   call the resolve walk directly (building session's choice).

## What changed in the picture

Against the picture of the swap, the thermal picture differs in these places, and nowhere else that was found:

1. Glass casts no sun shadow in the thermal picture (the sun's depth picture is drawn without see-through surfaces).
2. Glass is drawn solid; smoke and other see-through effects are kept out.
3. Effects, sprites, clouds, sky spheres, meshes made only of light-like materials, and decals are kept out.
4. Leaves and grass sway as in every other camera, and a leaf's cut-out holes no longer show its flat card.
5. Road markings no longer cover the road as cold sheets, and kerbs are no longer too warm (seen in a large city
   scene; markings are decals there).
6. Far hills that were missing are drawn (seen in a large terrain scene).
7. A sunlit surface on a shared level no longer counts the sun twice (ADR-0027, the amendment of 2026-12-21): in the
   plugin's test scenes each affected surface moved by one amount per material, from 0.2 °C to about 25 °C cooler.
8. A few single pixels in two of the plugin's test scenes (16 in all) differ by more than 0.05 °C; why is not known.
9. A one-sided glass sheet seen from behind is not drawn; glass hotter than about 64 °C can read up to about 0.06 °C
   high; a mesh part with no material at all is left out and listed.

## Known limits

- A world packed by FastGeo has no components for its packed objects: they carry no row and are drawn by their
  material's type at a shared level (the plugin's README, "Known limits").
- A shared level held from another hour, or pinned, draws the present hour's sun pattern about another hour's share:
  a mesh that is not flat reads too cold until the level has settled (ADR-0027).
- Every start and stop of a recording hands out or takes back the world's instance numbers, and the rows are then
  worked out again in full: about one second each time in a large unpacked city of about 37,000 components. A row
  reads only a mesh's class from the labels, so the proper version moves only when a class or the palette can change;
  it touches the cache that decides every mesh's class, where a mistake draws wrong temperatures with no error, so it
  is left for a change of its own.
- Every prepared material carries the switch in its shader, in every camera: in a large prepared city scene the
  graphics card took about 0.25 ms more per frame with no thermal camera at all, in the passes that shade materials.
  The way round it is a second shader per material, which is what the swap was.
- One value set per landscape material, whatever its paint.

## What would make it wrong

- A camera other than the thermal one with the plugin's view bit set (a project's own post-process volume): it would
  draw thermal values as colours. The bit is a project setting for that reason.
- A material edited after the scene tool ran in a way that bypasses the switch: the editor build names it (a switched
  pin that compiles its constant, a pin the switch does not feed); a packaged game cannot tell.
- An engine change to how a view's post-process user flags reach a material.
