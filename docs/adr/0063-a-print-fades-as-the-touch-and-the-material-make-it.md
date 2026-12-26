# 0063 — A print pulls a surface toward what touched it, and fades as the touch and the material make it

> **Status: Accepted 2026-12-26.** Builds on ADR-0061 (heat lines, spots, groups of 24) and ADR-0062 (pictures as shapes, waiting for them).

## In plain terms

Somebody leans a hand on a wall and walks away. A thermal camera still sees the hand, less and less. On drywall it is bright and gone
in a few minutes; on concrete it was never bright; on a thin steel sheet the fingers melt into one patch. A can from the fridge does the same with cold.

Such a trace is a **print**. A script, a Blueprint or C++ says what touched where, how warm it was and for how long ("a hand of 33 °C, five
seconds, here"). The rest is worked out: how strong the print is, how it blurs and how it fades come from the touch and from the material that was
touched. Nobody writes a fade curve. When a print can no longer be seen it removes itself.

An object without prints is drawn as before, to the byte.

## Decision

1. **A print pulls, it does not add.** At a pixel the surface has a temperature `T`. A print moves it part of the way toward the temperature of
   what touched it: `T = T + w (T_touch - T)`, `w` being the print's share there, between 0 and 1. So a print can never be warmer than the hand,
   the same words serve a cold can, and a surface that is itself as warm as the hand shows nothing.
   A recipe's spots (ADR-0061) come first, the largest rise among them as before; the prints pull at the result, so a hand on a hot bonnet leaves a cold print.
2. **Prints are taken oldest first.** Two hands on one place are warmer than one and not warmer than a hand; a can put on a warm
   print makes it cold, a hand put where the can stood makes it warm. That is an order in time, and it matters where two prints reach one another. So an object's
   prints are put into groups of 24 of their own, after those of the spots: a print goes into a group only once every older one that reaches it has its place, and
   among those that are free to go, near ones go together. A pixel skips the groups that do not reach it, and what it does take comes in the order of age.
3. **A surface whose temperature is given takes prints too** (a fixed one, `temp=`, or a temperature texture's). A recipe's rise is left out
   there, because the given number is taken to say it already; a touch comes after it.
4. **The fade is a calculation, one for each touch.** Heat runs along the depth of a slab that is touched on one face for the given time by a thick body
   that starts at the toucher's temperature. Then the toucher is gone and both faces lose heat to the air (10 W/m²K, convection and radiation in a
   room together). The share is the surface's own, over the time since; it is kept as a short table over the logarithm of time that all prints with the
   same material and touch share. Skin (0.37 W/mK, 1100 kg/m³, 3400 J/kgK) and a can of drink (counted as the water in it) are the two touchers.
   For a thick slab without loss it is a known formula, `w(t) = E_t / (E_t + E_s) * (2/pi) * asin(sqrt(t_c / (t_c + t)))`, `E` being
   sqrt(conductivity x density x specific heat) of each and `t_c` how long it touched; a test holds the calculation to it and to numbers made by another program.
5. **What was touched** is, in this order: the material the caller names (a type of the thermal library, or a preset); what the actor says of the slot
   under the point; what the library says of that slot's mesh and material; the actor's own `RS_Thermal=` tag on top of the class it is labelled with, or that label alone; and if nothing
   says, concrete, with one Warning for each material. These are the thermal sensor's own steps, read with the settings of the world's sensor (one that has a library before one that has none). The
   slot is found where the mesh lets a ray find it, else it is the mesh's first. The reply and one line of the log say which it was.
   Who knows better sets the first share and the time after which half is left by hand; those win.
6. **The outline spreads** by `sigma = sqrt(2 x diffusivity x t)`. A box and a round print widen their soft edge about the same middle and pale once there is
   no flat part left, so the warmth in them stays. A picture is read from a coarser copy of itself, one whose texels are as wide as the blur along the
   picture's longer side; along the shorter one, where they lie closer, the filter takes more of them, so that a foot spreads as far to its sides as to its toes. That holds up to four times as long as
   wide; a longer picture is blurred too much along its length. The coarsest copy has eight texels a side, which is a spread of a fourteenth of the longer side; past it the picture is stretched and pales by as much, and its outline is lost, as it is in truth by then.
   One that is laid on by the model's texture layout cannot be stretched: past that it only fades.
7. **A strip is a box that is older at one end**: two ends, a width and the seconds between them, for something that was drawn along a surface. Its share runs in a straight line between
   its ends; it spreads as its middle does, and goes when its newer end has gone. Among other prints its place in the order of age is that of its newer end: what touched its older end while it was
   still being drawn is taken as older than all of it.
8. **The end.** A print goes when its share is under 0.001; one that is there already when it is added (a touch of long ago) is not kept, and the answer says so. That is no error: the touch made sense. Prints do not outlive their world, and they do outlive a recording. They run on the thermal clock, as
   everything of this kind does: with the clock standing they stay as they are, and a solve or a spin-up does not age them.
9. **Limits.** An object has ten lines of 24, shared by spots and prints, and no line holds both: 240 prints, or 216 beside a car's 13 spots. When it is full the
   faintest print goes. No more than 32 prints may reach the middle of a new one, the faintest of them goes: a pixel there reads every
   one of them, and 240 large ones on one place cost several milliseconds. The new print counts too: where it is the faintest, the others stay and the answer says that it is not kept. The log says it once an object.
10. **The way in is one function** on the world's thermal subsystem, `AddThermalPrint`, for C++ and Blueprint, and the RPC `add_thermal_print` over
    it. A place is a point and the way out of the surface, in the world or along one of the actor's components, bones or sockets, on which the print then rides. An
    actor without a `UThermalUseComponent` gets one for its prints, and loses it with the last of them.
11. **A picture is waited for and kept,** as a recipe's is (ADR-0062, decision 6). `add_thermal_print` itself waits for it, so the next frame has it.
12. **The record.** `heat_from_use` of a frame's metadata gives such an object the number of its prints and the largest share. An object
    that has prints and is not in use has nothing else there.

## What is not known

- **How thick things are.** No material said so before: `Thickness_mm` is new in the presets, and every value there is an ordinary guess with no source.
  It decides how a print ends on what is thin (glass, sheet metal, drywall) and hardly at all how it starts. Conductivity, density and specific heat
  are ordinary handbook values.
- **How good the contact was.** The calculation presses the skin flat onto the surface. A light touch, a rough wall, paint, cloth and sweat
  (which cools as it dries) are left out.
- **Checked against one study** of hand prints on several materials (ISBA 2016): the times agree within a factor of about 1.5. No capture of our own was compared.
- **Very long touches.** The toucher is a passive body that cools from the face inward. A living hand or a sleeper is kept warm by its blood, so from some minutes on the calculated share comes out too low.
  Set `first_share` by hand there.
- **What lies under a label.** A class says one material for all of it: a car's is its black paint, which counts as on a wall board, not on sheet steel. Name the material where that matters.
- **The air's 10 W/m²K** is a room's. In wind a print on a thin sheet goes faster than is shown.
- **The last of a print on a thin sheet.** The calculation's steps in time are coarse there: on 1 mm steel its share is up to 12 % off (0.003 of the whole) once little is left.

## Consequences and limits

- **The touched object alone.** The hand itself does not get colder, and what lies beside or behind the surface knows nothing of the print. It has no part in the energy balance.
- **A print is as flat as its shape says.** Ball apart, it lies on what faces it and within its depth; on a strongly curved surface a flat one
  stretches, as ADR-0062 says of pictures.
- **An oval's soft edge** is that of the round print of its area, made wider or narrower with its sides: at its ends the share is locally up to 0.19 of the print's off.
- **No landscape.** Prints lie on meshes. `add_thermal_print` refuses a landscape in plain words. Hours of traffic on a road need something that is painted onto the ground,
  not 240 prints.
- **Nothing notices a touch by itself**, and wetness is not here.
- **Cost:** measured with one sensor of 1920 x 1080 before a wall that fills its frame, on an RTX 4090. 240 hands scattered over the wall add 0.2 ms to a capture on the graphics
  card at its full clock (roughly 0.5 to 0.9 ms while it idles at a low one, the blurred ones dearest), and 0.4 ms on the game thread; 24 add 0.07 ms and 0.04 ms. The dearest that the limits let through, 32 prints that each fill the
  whole frame, add 1.8 ms on the idling card. Without prints the capture's base pass took 0.077 ms, the
  same as the figure recorded when the warm spots were tried out; it was not measured side by side with the version before.

## Considered

- **Adding the rises, or the warmest wins.** Two hands of 33 °C would then make 40 °C, or a can would leave no trace on a warm hand.
- **A fade the caller draws.** It is what this record is there to avoid; the two numbers that can be set by hand are enough for what the calculation does not know.
- **One time constant for each material.** A print fades fast at first and then ever more slowly (as one over the root of time): no single constant is near it over more
  than one part of its life.
- **Groups by age alone,** 24 in a row from the oldest on. The simplest way that is right, and the first one built. Where something was touched all over, every group lies all over it,
  so every pixel looks at every print: 240 hands scattered on a wall then cost 2.3 ms on the idling graphics card.
- **Groups by place alone, as for spots.** Cheap, and wrong where two groups overlap: the order would be lost.
- **Heat in all three directions.** The spread along the surface and the fade along the depth part exactly for a slab that is the same all over; that is what is done here.
