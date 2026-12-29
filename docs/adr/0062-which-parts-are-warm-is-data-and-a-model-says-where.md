# 0062 — Which parts are warm in use is data, and a model says where they are

> **Status: Accepted 2026-12-26.** Amends ADR-0061: its decision 6 (the two presets) and its limits. The rises, the time law and
> the way to the pixel stand as they are there. **ADR-0064** (2026-12-26): a recipe also names the labels it stands for.
> Amended 2026-12-28: a bone's part has a size of its own (decision 2), and the guessed grille moved (decision 8).

## In plain terms

ADR-0061 made a car in use warm. Its figures and places were written in the program: a truck, a generator or a car with
its engine at the back needed a programmer. Now they are a **recipe** in an asset that anybody can open in the editor:
which parts are warm, how warm at which speed, how fast. A project adds recipes of its own beside the plugin's.

A recipe looks for its parts **by name**. A model with a mesh, a bone, a socket or an empty component called `hood` gets
its bonnet's warmth there, wherever that is; one with `exhaust_left` and `exhaust_right` has two warm exhausts. Only what a
model does not name is guessed from the size of its box, and the log says which parts were guessed.

A picture as a spot's shape (a hand) could only be thrown flat onto a surface, which stretches it on anything round. It can
now be **wrapped** round a pipe or an arm, or laid on by the model's **own texture layout**.

## Decision

1. **A recipe is data.** `UThermalUseRecipes` is a data asset that holds recipes by name. A recipe has a note (where its figures come
   from, and which of them are guesses) and **parts**. A part has a name, the words a model may call it by, the words that rule a
   name out (a steering wheel is no wheel), a box to guess, or none, and its warm spots. A spot's place and size are shares of
   its part's box, so one recipe fits a small car and a large one.
2. **Where a part is: its name first, then the guess.**
   - A **mesh** component whose name says so: the part's box is that mesh's.
   - An **empty** scene component or a **socket**: it has no size, so the box is the guessed size, at its place, in its own
     turn, times its own scale (not that of the bones above it: a root bone scaled by 100 is common). One that is not turned looks along the vehicle's front.
   - A **bone** *(amended 2026-12-28)*: the box of what it moves, which is every vertex of the finest level of detail that follows it, or a bone below it, with at
     least half its weight, in the pose the mesh was made in; worked out once for a mesh and kept. Where the vertices cannot be read (a
     packaged game keeps them, unless it frees them with `r.FreeSkeletalMeshBuffers 1`: then only where the mesh asks for it) or none follows it, the box the bones below it span. Where that is no surface
     either, the guess, riding on the bone. **Never the bone's own place as the middle of the part**: that is where the part turns. Until
     then it was, and the hoods of a city's cars were warm at the windscreen, half a metre behind their middle. Where several meshes
     share a skeleton, the one whose skin follows the bone says it. A wheel's bone is its hub, which is the wheel's middle.
   - **Every match counts**: two exhausts are two. A name that comes twice counts once.
   - A **hidden** mesh names nothing, nor do its bones and sockets, as it does not count for the vehicle's box.
   - **No match: the guess**, or nothing where the recipe says that the part is not to be guessed.
   - A camera, a lamp or a sound names nothing but, as before, a wheel: a camera called `HoodCam` is no hood.
   - The wheels keep the rules they had: a corner each, a size a wheel can have, one that is named twice counted once.

   A spot rides on what named it, so a bonnet that opens carries its warmth. One line of the log for each object says how each part was
   found. A recipe that finds no part at all is tried again when the actor's components change.
3. **Two assets, the project's first.** The plugin's (`/RealisticSensors/SensorPresets/Thermal/Use/DA_ThermalUseRecipes`) has
   `Car` and `ElectricCar`, with the figures of ADR-0061 to the digit; `Content/Python/thermal_use_recipes.py` makes it and a test
   holds its figures. A project names its own as `UseRecipes` under `[/Script/RealisticSensors.ThermalWorldSubsystem]`. A
   recipe of the same name there takes the plugin's place. Both are named by a path alone, which a cook does not follow, so the plugin
   itself tells every cook to take them.
4. **The tag and the component name a recipe** (`RS_ThermalUse=<recipe>`, `UThermalUseComponent::Recipe`). The list of presets in
   the code is gone. A name nobody knows is an Error that lists the known ones. A component without a recipe has its own list
   of spots, as before.
5. **Three ways to lay a picture on.** *Flat*: thrown along the spot's Z, as before. *Wrapped*: the spot sits on the axis of the pipe
   (its Y) and its Z points to the picture's middle; the place in the picture is the length along the surface at the radius the spot
   gives, and it warms only what faces away from the axis and lies within half a radius of that radius. *By texture*: the
   mesh's own UV 0 inside a rectangle of it, only inside the spot's box. No texture slot of any material is taken for it, and
   materials prepared before need not be prepared again.
6. **A recording's first frame has its pictures.** Beside the wait for shaders (ADR-0053), a thermal sensor waits at a
   recording's start until the pictures of its world's warm spots are built, streamed in at full size and on the graphics card, 10
   seconds at most; then it warns and records. The engine's web server drops a connection that is idle for 15 seconds, and nothing answers it
   during the wait. A read from the disk that has begun is waited for to its end, whatever the clock says. A picture that was late is
   not waited for again until it has been ready; each recording that starts without it says so. This runs in a packaged game too. A picture that appears during a
   recording may still come some frames late.
7. **More than 24 spots of one object are counted, not listed, in a frame's metadata**: `spots` and `largest_rise_c` instead of
   `spots_rise_c`. Writing 240 of them took 0.6 ms of every capture. Spot names are written in lower case, there and by `set_thermal_use`: a packaged
   game keeps no letter case of a name, so the same recipe gave other names there than in the editor.
8. **The guessed grille lies between the headlights and fades** *(amended 2026-12-28)*. It lay on the bumper, 0.6 of the car's width wide, with an
   edge that drew a line across it. Its middle is now at 0.43 of the height (two saloons and an off-roader measured 0.38, 0.42 and
   0.48), its half size 0.18 of the width and 0.06 of the height (0.17 to 0.19, and 0.05 to 0.07), and the spot reaches beyond that and is half as
   warm at about the grille's edge. A car that has no grille shows a soft patch there.

The number of spots an object can have, the groups of 24, and the picture sheet are in ADR-0061 (decision 7, amended 2026-12-26).

## Why half a radius, and why from the axis

A wrapped picture has to forgive a radius that is not quite right (an arm is no cylinder, a pipe has a flange) and must not warm
what stands behind the pipe. Half a radius either way does both on what was tried. Looking away from the axis is what keeps the inside of
an open pipe cold.

## Limits

- **A guess is a guess.** It is the shape of an ordinary car. Where it matters, name the part.
- **A named mesh is taken whole.** A mesh `exhaust` that is the whole pipe from the engine to the tail is warm all along, and its
  spot reaches past it: name the tail piece, or put an empty component there.
- **A bone's part is as large as what follows it.** A bone that moves half the car gives a bonnet as large as half the car: name
  that part by an empty component.
- **A wrapped picture lies round one straight axis.** A bent pipe needs a spot for each straight piece, or the texture layout.
- **By the texture layout, a picture comes as often as the layout repeats** inside the spot's box, and as large as the layout makes it.
  It was tried on ordinary meshes, not on a Nanite one.
- **Overlaps** still give the largest rise. Prints that fade came with ADR-0063; pictures pulled along a path are not here.

## Considered

- **A table in the ini file.** It cannot hold a picture, and nobody sees the choices in the editor.
- **One asset, copied by whoever wants another recipe.** The copy would never hear of a better figure in the plugin's.
- **A tag for each part on the model.** Components have names already, and bones have nothing but names.
- **The nearest name wins, one part each.** A car with two exhausts would have lost one.
- **Wrapping by the surface's own slope,** with no axis to give. It has no meaning at the edge of the picture, and it differs with every
  bump of the model.
