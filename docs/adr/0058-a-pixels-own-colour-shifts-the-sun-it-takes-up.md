# 0058 — A pixel's own colour shifts the sun it takes up

> **Status: Proposed 2026-12-24 — built on a work branch for review, off by default.** The physics was given to the
> building session by the session that planned it; where a choice below is the building session's it says so.

## In plain terms

A thermal camera sees lane paint, a tar patch, the bricks of a wall and the stains on concrete by day, because dark
spots take up more sunlight than pale ones and get warmer. After sunset the difference fades. The plugin gave each
surface **one** absorptivity (`alpha`, the share of sunlight taken up), so a road was one flat temperature with noise
on it. Now, when a sensor asks for it, each pixel's own colour moves `alpha` a little up or down.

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

   `Strength` and `Limit` are the sensor's (`Config.AbsorptionDetailStrength`, default 0 = off, and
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
4. **`Yref` is the material's mean luminance**, so over one tile of its texture a surface keeps on average the
   absorptivity its table gives. The scene tool measures it with the engine's material baking, over one tile of the
   texture coordinates, of a masked material over the texels its cut-out leaves (at its own clip value), and writes it
   as the material's parameter `ThermalColourMean`. A colour or a cut-out that depends on where or on what the surface
   is, or on how it is looked at (world position, per-object or custom primitive data, a Fresnel term, the screen), is
   not measured: −1, and `Yref = 1 − alpha`. Vertex colour is taken as white instead: a mesh without it draws white,
   and every material imported from glTF multiplies by it, so leaving those unmeasured left whole models shifted. The
   tool lists such materials apart. A measuring that itself fails changes no stored value.
   The parameter sits in each material and is wired into `MF_ThermalSide`, as `ThermalColumn` is, not inside the
   function: a parameter inside a shared function has one default for every base material that calls it.
5. **Colour misleads for some surfaces.** Green leaves are bright in the near infrared, where half the sun's heat is;
   skin likewise; the colour seen at glass and water is not the surface's. Their presets carry `Detail` 0, every other
   preset 1.
6. **The way in is a wire.** `MF_ThermalSide` has two optional inputs, `OwnBaseColor` and `ColourMean`. The scene tool
   feeds the first from the source it already gives the switch. A material prepared before keeps drawing as it did; a
   sensor with the strength above 0 says once how many such materials its scene holds (editor runs: a packaged game
   has no graph to ask).
7. **Off is the picture of before, byte for byte.** The detail travels in texel 7 of a value line, which is 0 unless
   the strength is above 0, and the shader's work sits behind a branch on it.

## Consequences and limits

- The table's `alpha` covers the whole solar spectrum, the picture's colour only the visible part. For paint, mineral
  and wood the two go together; for leaves, some dyes and some dark "cool" paints they do not.
- BaseColor may hold painted-in shade. A photograph's dark joints count as dark material.
- The average holds over one texture tile, not over a view, and not over a mesh that uses only a part of its texture
  (one texture for a whole car): the surface's average absorptivity then moves by up to the limit. Not handled.
- Where vertex colour paints a mesh or blends its layers, the mean measured with white is wrong, and the surface shifts
  as a whole by up to the limit.
- A colour changed at run time on a dynamic material instance keeps its parent's mean, unless `ThermalColourMean` is set
  with it.
- A level seeded under a frozen clock after sunset has no detail of its own; one on ground keeps what its ground gives,
  whose slope is seeded at the mean of the day.
- A library or palette saved before the multiplier existed reads 1 for every type, its leaves and glass included:
  nothing in the file tells them apart. Set it by hand there.
- Landscapes drawn by the plugin's own functions (`MF_Thermalize`) have no detail in this version.
- The slope is one number per level: the detail near a cast shadow's edge has the level's history, not the pixel's.
- DEBT: `sensor_config.json` names the two settings only while the strength is above 0 (the comment at the line says
  why, and what the proper version is).

## Considered

- **A fixed gain per unit of colour, or a formula of the hour.** No history: it would need its own lag and its own
  night, and disagree with the level it sits on.
- **One level per pixel.** The true answer, at a cost no real-time camera pays.
- **The scalar inside `MF_ThermalSide`.** Tried on paper first; see 4.
