# 0066 — Rain wets a surface, and it dries

> **Status: Accepted 2026-12-30 (owner) in substance; being built.** Built so far: the film on a thermal level and what it does
> to the level's temperature (decisions 1 to 5). No picture shows it yet: which pixels the rain reaches, and how they are
> drawn, come next. The choices and the figures are the building session's.

## In plain terms

Rain cools a road, darkens it, and leaves when it has dried. Until now only an object with a thermal component of its own knew
rain, and only while it fell; the levels that roads, houses and terrain read did not know it at all. Now each such level has,
beside its dry temperature, that of the same surface with a film of water on it. It is born with the first rain, follows its own
balance, and goes when the surface is dry and as warm as the dry one again.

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

## How close it is

Measured against a model of the ground in thin layers, with the same weather. Wet less dry, for five hours from the rain on:

| | difference, rms | at most | dry after: layers / this |
|---|---|---|---|
| Asphalt, a summer shower | 1.5 °C | 3.0 °C | 55 / 52 to 62 min |
| Concrete, the same | 0.8 °C | 1.6 °C | 88 / 82 to 94 min |
| A puddle of 5 mm | 0.9 °C | 2.4 °C | 599 / 598 to 600 min |
| Asphalt, an evening shower | 0.8 °C | 1.4 °C | 179 / 178 to 180 min |
| Asphalt, a cool damp day | 0.2 °C | 0.5 °C | 327 / 328 to 338 min |

## Limits

- **After a shower a road warms back too slowly.** An hour after summer rain the wet asphalt is 7.5 °C cooler than the dry one, where the
  layers say 4.6. That is the ground's two temperatures, not the water: the dry road is as far off after any quick change.
- **How much water a road holds is fitted, not measured.** No source was found; the amounts are those with which a watered street in Paris
  comes out as it was measured.
- **A twin of asphalt lives for days** after the film has gone, for the ground below stays some tenths of a degree colder that long. Its
  surface is within 0.3 °C of the dry one after half a day.
- **No flowing water, drops, spray, wet clothes, dew or ice.** Snow is as it was.
- **An inline material stamped from the preset asphalt, plaster, wood, fabric, vegetation, water or ice** gets a level of another name than
  before, for the amount of water is a part of what the name is made of.

## Considered

- **Wetness in the level itself.** One temperature fewer, but the dry places of the same road, under a bridge or a car, would have none.
- **A film that is there only while it rains**, as a thermal component's. A road is wet for an hour after the rain, and that is when it looks most unlike a dry one.
