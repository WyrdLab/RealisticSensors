# 0058 — A pixel's own colour shifts the sun it takes up

> **Status: Accepted 2026-12-25 — on by default (the owner's decision).** Proposed 2026-12-24, and off by default until
> then. The physics was given to the building session by the session that planned it; where a choice below is the
> building session's it says so. Amended 2026-12-28: the mean colour is measured on the surfaces that draw the material (decision 4). Amended
> 2026-12-29: what is known by its spread is averaged over, and what is tried is really drawn (decision 4).

## In plain terms

A thermal camera sees lane paint, a tar patch, the bricks of a wall and the stains on concrete by day, because dark
spots take up more sunlight than pale ones and get warmer. After sunset the difference fades. The plugin gave each
surface **one** absorptivity (`alpha`, the share of sunlight taken up), so a road was one flat temperature with noise
on it. Now each pixel's own colour moves `alpha` a little up or down, unless a sensor turns that off.

How much warmer that makes the pixel is not a new formula. The world already works out how a surface warms and cools
over the day. It now does so twice for each surface: once as it is, and once for a **twin** that takes up slightly
more sun and has lived the same hours. The difference between the two says what one more unit of `alpha` is worth now.
At noon it is much, an hour after sunset little, and over heavy ground some of it lasts into the night.

## Decision

1. **The shift.** With `Y` the linear luminance (Rec. 709) of the scene material's own BaseColor at the pixel:

   ```
   dAlpha = clamp(Strength · Detail · (Yref − Y), −Limit, +Limit)      alpha + dAlpha kept inside 0.02..0.98
   T     += dAlpha · (LevelSlope + SolarGain_C · Sun_Visibility · (saturate(N·Sun) · ShadowVis − PatternMean))
   ```

   `Strength` and `Limit` are the sensor's (`Config.AbsorptionDetailStrength`, default 1, 0 = off, and
   `Config.AbsorptionDetailLimit`, default 0.25); `Detail` is the material's own multiplier
   (`FMaterialThermal::AbsorptionDetail`), which belongs to the value set a surface draws with and not to its level: two
   inline slot overrides that differ only there share one level and draw each with its own. The second bracket is the shader's sun pattern (ADR-0026) for one unit of
   `alpha`. An `alpha` a table puts outside 0.02..0.98 is its own bound: it alone shifts nothing (building session's
   choice).
2. **`LevelSlope` comes from the world's own solver** (`FThermalLevel::AbsorptionSlope_C`): a twin with
   `alpha + 0.05` goes through the same equilibrium, time constant, dilution and ground, from the same seeds, and the
   slope is `(twin − level) / 0.05`. The twin's ground has a slope of its own (`DeepAbsorptionSlope_C`). The state is
   kept as the slope, and advanced whether or not a sensor uses it, so the history is there when one is switched on. A
   thermal component that relaxes toward its equilibrium has a twin too; one on the full heat balance has slope 0 (that
   balance has no bulk sun term), so only the sun pattern moves its pixels.
3. **A given temperature has no detail:** a fixed or textured surface, a pinned level, a heat source, a surface that
   reads the air.
4. **`Yref` is the material's mean luminance on the surfaces that draw it**, so a material keeps on average the
   absorptivity its table gives. The scene tool measures it with the engine's material baking and writes it as the
   material's parameter `ThermalColourMean`. *(Amended 2026-12-28; until then it was measured on a flat square, over one tile
   of the texture coordinates.)* **How:** 16,384 points are spread by area over every mesh of the map that draws the
   material, instances, skeletal and spline meshes included, and each is drawn as a square of two pixels that carries the point's own
   texture coordinates, normal, tangent, vertex colour and place in the world, with a real step of 2 mm from pixel to pixel (a colour that works
   out its normal from screen derivatives needs one). Of more than 1,024 instances (256 where the
   colour reads what the object is) as many are chosen, each as often as its area says. The seed is fixed: the same scene gives
   the same number. Of a masked material the points its cut-out leaves count, at its own clip value. The points of each square
   kilometre are drawn from its own middle, since the baking holds a place as a float.
   - **What is known by its spread is averaged over:** an instance's random number, at 0.125, 0.375, 0.625 and 0.875 of its even spread from 0 to 1,
     and the custom data that the map's instances and objects have, by their area (of more than 16 different ones, 16 spread evenly over them). How far the mean
     moves between them is no reason to refuse it: it is the average colour of the surfaces, as over any texture.
   - **What is not known is tried:** custom data that nothing in the map has, which only a running game can give (0, 0.5 and 1, all numbers together and one by
     one: a car's paint is there, and the copy of the car that stands in the map has none), the side it is looked at from (face on; also 40
     and 60 degrees), the camera's distance (10 m; also 1 and 100 m), the place on the screen (the picture's halves
     against each other). How far the mean moves is added up over these: more than 0.05, and the colour counts as not measured.
   - No decal lies on the points: it is no part of the material. The tool makes a copy of the material in memory in which all these are parameters, and draws
     a new instance of it for each set of values: the engine's baking keeps the values it first drew an instance with. *(Until 2026-12-29 one
     instance was set anew, so every draw gave the first picture again, every move read 0.000 and nothing was refused for one.)*
     The tool lists what was averaged and what was tried, with the moves (`colour_assumed`).
   - **Not measured (−1, and the surface has no detail):** a colour or a cut-out that reads a landscape's layers, a runtime virtual texture, the
     scene's other pictures, a mesh's painted texture, a particle, or the place in the vertex shader; one that hangs on what is tried by more than 0.05; one that reads such a number where the copy cannot replace it
     (inside a function instance or a layer); written shader code that names the pixel's parameters or the view; one the baking cannot compile, which it draws black without
     a word (on 5.8 a clear coat with a normal of its own is one: many a car paint); a surface more than 20 km from the world's origin
     (where the colour reads what the object is, also one that reaches more than 5 km from its own). Only what the colour itself takes counts: of material attributes
     the BaseColor, of a static switch the side in use, and not how sharp a texture is read.
   - **On nothing** (no mesh of the map draws the material, or it is a terrain's): over one tile of its texture coordinates on a flat
     square, as before, vertex colour taken as white; one that reads the surface in any way is not measured.

   The square left out too much: nearly nine in ten of a large city's materials read the surface (a blend by the normal alone in
   six of ten), so its walls and roads had no detail at all. Until 2026-12-25 `Yref = 1 − alpha` stood in for
   a colour that cannot be measured. With the
   detail on by default the stage tests showed what that does: the guess is far from the real colour, so the surface
   moved as a whole and its texture with it (a pond 7 °C, blended terrain 4 °C warmer at noon). A measuring that itself fails changes no stored value.
   The parameter sits in each material and is wired into `MF_ThermalSide`, as `ThermalColumn` is, not inside the
   function: a parameter inside a shared function has one default for every base material that calls it.
5. **Colour misleads for some surfaces.** Green leaves are bright in the near infrared, where half the sun's heat is;
   skin likewise; the colour seen at glass and water is not the surface's. Their presets carry `Detail` 0, every other
   preset 1.
6. **The way in is a wire.** `MF_ThermalSide` has two optional inputs, `OwnBaseColor` and `ColourMean`. The scene tool
   feeds the first from the source it already gives the switch. A material prepared before keeps drawing as it did; a
   sensor with the strength above 0 says once how many such materials its scene holds (editor runs: a packaged game
   has no graph to ask).
7. **Off (strength 0) is the picture of before, byte for byte.** The detail travels in texel 7 of a value line, which is
   0 unless the strength is above 0, and the shader's work sits behind a branch on it.
8. **On by default, at strength 1** (owner): a pixel absorbs what its colour does not reflect. `sensor_config.json` of a
   material-mode sensor always carries the strength and the limit.

## Consequences and limits

- The table's `alpha` covers the whole solar spectrum, the picture's colour only the visible part. For paint, mineral
  and wood the two go together; for leaves, some dyes and some dark "cool" paints they do not.
- BaseColor may hold painted-in shade. A photograph's dark joints count as dark material.
- The average holds over all the surfaces of the map that draw the material, not over a view and not over each of them: where
  one material paints a pale wall and a dark one, the dark one is warmer as a whole, as it should be, and the two together keep the table's
  average.
- One material has one mean, measured in the first map of the run that draws it. Another map can show other parts of it.
- The mean follows the scene as it stood when the tool ran. Meshes placed or repainted later do not move it until the next run.
- A colour changed at run time on a dynamic material instance keeps its parent's mean, unless `ThermalColourMean` is set
  with it.
- A level seeded under a frozen clock after sunset has no detail of its own; one on ground keeps what its ground gives,
  whose slope is seeded at the mean of the day.
- A library or palette saved before the multiplier existed reads 1 for every type, its leaves and glass included. Each
  sensor names, once per table, the types whose recorded preset is one of 5's while their multiplier is not 0, with the
  command that sets it. A type saved as `Custom` says nothing of what it is, and the values on an actor's thermal
  component (its own, its slot overrides') are not looked at: set those by hand.
- Landscapes drawn by the plugin's own functions (`MF_Thermalize`) have no detail in this version.
- The slope is one number per level: the detail near a cast shadow's edge has the level's history, not the pixel's.

## Considered

- **A fixed gain per unit of colour, or a formula of the hour.** No history: it would need its own lag and its own
  night, and disagree with the level it sits on.
- **One level per pixel.** The true answer, at a cost no real-time camera pays.
- **The scalar inside `MF_ThermalSide`.** Tried on paper first; see 4.
