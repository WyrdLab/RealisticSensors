# 0066 — Rain wets a surface, and it dries

> **Status: Accepted 2026-12-30 (owner) in substance — on by default.** The choices and the figures are the building session's.

## In plain terms

Rain cools a road, darkens it, and leaves when it has dried. Until now only an object with a thermal component of its own knew
rain, and only while it fell; the levels that roads, houses and terrain read did not know it at all. Now each such level has,
beside its dry temperature, that of the same surface with a film of water on it. It is born with the first rain, follows its own
balance, and goes when the surface is dry and as warm as the dry one again.

In material mode the picture shows it. What faces the sky and has nothing over it is wet: it has the wet temperature, sends out heat as
water does, and is smooth enough to mirror the sky and the houses. A wall, the ground under a bridge and the ground under a parked car
stay dry, and when the car drives off after the shower its dry patch is there. `Config.bWetSurfaces` False draws the dry surfaces.

## Decision

1. **A wet twin beside the level, never in its place.** The level stays the dry surface: a place under a roof reads it. Where no
   rain fell there is no twin, no cost, and every number is as before, bit for bit.
2. **The film.** Rain fills it, evaporation empties it, and what the surface cannot hold runs off. It holds
   `FMaterialThermal::WaterHold_mm`: a quarter of a millimetre on asphalt, 0.4 on concrete, plaster, soil and leaves, 0.2 on wood,
   0.05 on metal, glass, plastic and paint, nothing on skin, cloth, water and ice. Below 0.15 mm the surface is wet in part. A material
   that says nothing takes its kind's.
3. **Evaporation is one more exchange in the one balance**, toward the temperature at which nothing would evaporate, and falling
   rain another, toward the air's wet-bulb temperature. Vapour leaves through the same air layer as heat, so wind counts for both. Where
   a step would take more water than there is, it takes what is there. Never dew.
4. **Wet looks darker to the sun** where the surface is rough and porous: `albedo_wet = A / (n² (1 − A) + A)` with n = 1.33. Asphalt takes up 0.94 of
   the sun in place of 0.90. Water's emissivity is 0.98.
   Ref: Ångström 1925; Lekner & Dorf, Applied Optics 27 (1988) 1278, who measured 0.141 dry and 0.084 wet on black mould (this gives 0.085),
   and 0.182 and 0.091 on sand (this gives 0.112).
5. **The film steps at most 300 s at a time**, whatever the clock's step. With 900 s asphalt was dry after 22 minutes where the model
   it is measured against says 55. A cold start or a steady-state solve in rain begins with the whole film, in balance with it.
6. **Where the rain gets to: which way a surface faces, times what stands over it.** Full from a slope of about 70 degrees down to level ground, none
   on a wall. What stands over it is one depth map from straight above, in the twelfth square of the table the past suns' maps are in
   (ADR-0059), so no material binds a texture more. It is drawn with the first rain, every five simulated minutes while it rains, and where the view
   leaves its footprint of 210 m. After the rain it stays, and with it the dry patches.
7. **What moves is not in the map, and does not ask it.** Its own top is wet by which way it faces. What has stood for five minutes is
   parked and covers its ground.
8. **A pixel lies between the dry surface and the wet one**, each with its own part of the sun. How far the wet surface's sunlit places
   stand above its shaded ones moves at the pace of its temperature: taken as settled from the first drop, shaded asphalt was shown
   17 °C too warm two minutes into a shower. It has with the wet emissivity and a roughness of
   at most 0.25 as far as it is wet. The mirrors (ADR-0060, ADR-0065) and the heat of use (ADR-0061) come after, as for any surface. A pixel's own colour
   counts for less when wet: water darkens a light spot more than a dark one.
9. **By hand**: `wetness_frac` in the climate profile, a weather volume or `set_environment`, 0 to 1; the film is held there and neither dries nor
   fills. -1, the default, leaves it to the rain.

## How close it is

Measured against a model of the ground in thin layers, with the same weather. Wet less dry, for five hours from the rain on:

| | difference, rms | at most | dry after: layers / this |
|---|---|---|---|
| Asphalt, a summer shower | 1.5 °C | 3.0 °C | 55 / 52 to 62 min |
| Concrete, the same | 0.8 °C | 1.6 °C | 88 / 82 to 94 min |
| A puddle of 5 mm | 0.9 °C | 2.4 °C | 599 / 598 to 600 min |
| Asphalt, an evening shower | 0.8 °C | 1.4 °C | 179 / 178 to 180 min |
| Asphalt, a cool damp day | 0.2 °C | 0.5 °C | 327 / 328 to 338 min |

## What it costs

Nothing that could be measured. The thermal pass with the card drained after it, 1920 × 1080 on an RTX A6000, one camera recording every frame
over a yard that fills the picture, wet and dry by turns on one sensor, three runs: dry 6.6, 6.7 and 7.1 ms, wet 6.4, 6.4 and 7.1 ms. Dry in the build
before the rain came into the picture: 6.8 and 6.9 ms. So a cost below about half a millisecond would not have been seen.

## Limits

- **After a shower a road warms back too slowly.** An hour after summer rain the wet asphalt is 7.5 °C cooler than the dry one, where the
  layers say 4.6. That is the ground's two temperatures, not the water: the dry road is as far off after any quick change.
- **How much water a road holds is fitted, not measured.** No source was found; the amounts are those with which a watered street in Paris
  comes out as it was measured.
- **A twin of asphalt lives for days** after the film has gone, for the ground below stays some tenths of a degree colder that long. Its
  surface is within 0.3 °C of the dry one after half a day.
- **Rain falls straight down.** A wall stays dry in a storm. On a sloping roof the rain counts in full.
- **Ground that was wet turns dry at once where a car comes to stand on it**, and ground a parked car leaves in the rain is wet at once.
  The map knows covered and open, not since when.
- **A mirror shows wet surroundings as dry**: the boxes of ADR-0065 and the mirrored ground have the dry temperatures.
- **Shaded ground in the rain can read up to 3.5 °C off**: the film is worked out for the sunlit surface, and the shade follows from it.
- **A glass roof covers nothing**, for it is not in a depth map. Gaps up to two squares of the map wide (0.4 m) are closed in it, so a car
  whose cabin floor has a slit under a glass roof still keeps its ground dry; a real gap that narrow in a roof lets no rain through. With several cameras the map lies around what the first one looks at: another that
  looks elsewhere sees the ground under a bridge wet.
- **Terrain drawn by the plugin's own landscape function** gets no film. Terrain with a prepared material does.
- **An object with a thermal component of its own** keeps that component's older rule: wet while it rains, by how hard, and dry after.
- **No flowing water, drops, spray, wet clothes, dew or ice.** Snow is as it was.
- **An inline material stamped from the preset asphalt, plaster, wood, fabric, vegetation, water or ice** gets a level of another name than
  before, for the amount of water is a part of what the name is made of.

## Considered

- **Wetness in the level itself.** One temperature fewer, but the dry places of the same road, under a bridge or a car, would have none.
- **A film that is there only while it rains**, as a thermal component's. A road is wet for an hour after the rain, and that is when it looks most unlike a dry one.
