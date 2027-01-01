# 0060 — A smooth surface mirrors the sky

> **Status: Accepted 2026-12-25 (owner) — on by default**; until then it was proposed and off. The physics and the
> packing were given to the building session by the session that planned it; where a choice below is the building
> session's it says so. Pays the debt of ADR-0032 decision 4, for the sky and the ground (not for the objects around a
> mirror).
>
> **Decision 2 changed 2027-01-01 (owner): a mirror shows the mean of the sky over its whole lobe.** Until then it looked one
> way only, and the rougher the surface, the softer its horizon was drawn. Pictures with smooth or wet surfaces are
> different since ("How right it is").

## In plain terms

Everything a thermal camera sees is partly the surface's own glow and partly a reflection. A matt surface reflects a
blur of all it faces. A smooth one (glass, car paint, water, a wet road) is a mirror: it reflects what lies in one
direction, and it reflects more the flatter you look at it. What it mirrors is mostly the sky, and a clear sky is very
cold to a thermal camera: -20 °C and less overhead. So a windscreen, a bonnet or a wet strip of road looks colder than
it is, by several degrees, and the more so the lower the camera stands.

Until now every surface of the thermal picture was matt. With `Config.ShineStrength` above 0 a smooth one mirrors, and
the default is 1. How smooth it is, is read from its own material. Its temperature does not change, only what the camera
sees of it.

## Decision

1. **The law of the surface**, per pixel, in material mode. With `c = |N · V|` (`N` the mesh's normal, `V` the
   direction to the camera), `r` the scene material's own roughness and `eps` the surface's emissivity:

   ```
   g   = ShineStrength · (1 − r)²
   rho = (1 − eps) + g · eps · (1 − c)⁵                    the reflected share; the emissivity in force is 1 − rho
   w   = g · ((1 − eps) + eps · (1 − c)⁵) / rho            the part of the reflection that is a mirror's
   E   = (1 − w) · E_diffuse + w · E_mirror                radiances, not temperatures and not sky shares
   ```

   Emissivity and reflectance add to 1 at every angle. `(1 − c)⁵` is Schlick's approximation of Fresnel's law (1994).
   `E_diffuse` is what the surface reflected before (ADR-0032). Mixing radiances matters: mixing the sky shares
   instead was up to 4.5 °C wrong in the design's model.
2. **What a mirror sees.** One way it looks, the elevation picks what is there. Above the horizon: the sky of that direction, by
   the angular law, the level and the cloud term the tilt table already uses (`BuildSkyDirectionTable`). Below: the
   ground, at the temperature the diffuse half uses. The two are blended with a smooth step over ±2°. A
   surface under a roof (`SkyOpenness` below 1) takes that share of sky and ground for the rest.
   **How many ways it looks.** Only a perfect mirror looks one way. A rougher one looks all over a lobe, and at a flat view most of
   the lobe lies higher than the one mirrored direction, where a clear sky is colder. So the sky and the ground are their mean over the
   lobe of a GGX surface of the material's roughness (alpha = `r²`, the normals that are seen), looked up in 32 fixed
   ways, the same in every pixel, so there is no grain. Up to a roughness of 0.01 a surface is a perfect mirror and looks
   once. One function does it (`RsThermalMirroredSky` in `ThermalSide.ush`), for a picture with boxes (ADR-0065) and for one with rays
   (ADR-0067).
3. **Whether it mirrors is never guessed.** A material whose own roughness does not reach the thermal side does not
   mirror (input `OwnRoughness` of `MF_ThermalSide`, −1 when not wired). Nor does one with nothing on its Roughness pin:
   the engine draws that pin as 0.5, but nobody said it, so the scene tool wires −1 for it. (A material whose attributes
   come from a function or a blend gives no sign of an unset roughness: its 0.5 is taken as said.) A sensor with the strength above 0 says once
   how many such materials its scene holds (editor runs: a packaged game has no graph to ask). Without a resolved sky
   nothing mirrors, said once.
4. **The reflected radiance travels in channel B.** All four channels are taken, so a mirroring pixel gives up its sky
   view: `B = 4 + 4x` at or above 0 °C, `8 + 8x` below, where `x` is the place of the reflected radiance between the
   coldest and the warmest thing this picture can reflect. Each range is one half-float octave, 1024 steps. With something hot around, the steps are not even (ADR-0065, Limits). `x` stays
   one step inside both ends. `ThermalPixelDecode.h` states the layout.
5. **One set of surroundings per picture.** `ResolveShine` works out the two ends and the tables once at the capture,
   from the environment kept with that frame, and the decode reads the ends from the same copy. A picture decoded some
   ticks later, when the sky has moved on, still gives what was drawn. The sensor keeps the tables while nothing they
   come from has changed (about 0.2 ms of the game thread to work out).
   Building session's choices: the ends are the least and the greatest of everything in the tables, the ground and the air, so
   nothing is cut off; the sky by direction is held every 0.5° of elevation. What that costs grows with the dryness of the
   air, not with cold: for a perfect mirror it is at most 0.3 °C at a dew point of −12 °C or above. At the driest sky the
   model takes (dew point −20 °C) it is up to 3.6 °C, 0.2° above the horizon; the blend at the horizon leaves about 1 °C of it.
6. **What is written.** `debug_emissivity` is the emissivity in force. `debug_sky_view_factor` is NaN on a mirroring pixel.
   The new `debug_reflected_env_temp` is the temperature of the reflected radiance on every surface pixel, so a reader closes
   the picture with `L = eps · B(T) + (1 − eps) · B(T_env)`. A matt pixel of emissivity 0.99 or more is the exception: it
   reads its surface temperature, with no reflected part, as before. `sensor_config.json` of a material-mode sensor always
   carries `shine_strength`.
   A reader takes a missing `shine_strength` as 0: the recording was made before this.
   Building session's choice: `bExportAllDebugChannels` includes the new channel only while the strength is above 0, so
   a recording without shine keeps the set of files it had. An output that names the channel gets it always.
7. **Off (strength 0) is the picture of before, byte for byte**, and so is every pixel that does not mirror. The
   tables are packed only when a sensor asks for them, and the shader's work sits behind a branch.

## How right it is

What `raw` shows against the mean of 512 rays over the lobe, on mirroring pixels, root mean square in °C, before decision 2 changed
and since:

| | before | since |
|---|---|---|
| a street after rain, by day: the wet road near the horizon, beyond the car | 3.1 | 0.07 |
| a second such street: bare wet road, from the horizon to the camera | 1.57 | 0.06 |
| all mirroring pixels of the first street, the soft boxes round its car and wall among them | 1.46 | 1.18 |
| a dry town with parked cars, at night | 0.29 | 0.28 |
| the same town under a hot dry sky, by day | 0.56 | 0.58 |

Computed for sky and ground alone, the worst of four skies (a clear night, a hot dry day, clouds, frost):

| Roughness | 0.05 | 0.1 | 0.15 | 0.25 | 0.4 | 0.6 |
|---|---|---|---|---|---|---|
| a wet floor, before | 0.1 | 0.6 | 1.5 | 2.9 | 3.3 | 1.8 |
| since | 0.04 | 0.08 | 0.10 | 0.08 | 0.04 | 0.01 |
| bare metal (emissivity 0.3) at any angle, before | 0.1 | 0.5 | 1.2 | 2.7 | 3.4 | 2.3 |
| since | 0.04 | 0.12 | 0.17 | 0.25 | 0.22 | 0.10 |

The worst hundredth of those pixels is off by up to 0.35 °C on the floor and 0.7 °C on the metal; before, by up to 14 and 15 °C.

Under the hot dry sky the picture with boxes did not get better: what is left is the boxes' own error (ADR-0065), and the old
horizon, which was too warm, stood against a part of it. A picture with rays hardly changed: in each of the four views fewer than 600
pixels of two million, by at most 0.14 °C.

**Colder at a flat view, warmer from above.** Seen from straight above, a rough mirror looks away from the zenith too, and the zenith
is the coldest part of a clear sky. A level plate of roughness 0.63 under an open clear sky, seen from overhead, mirrors a sky at -24 °C
and not at -31, and its whole reflection is 0.9 °C warmer. For that plate the two laws meet at a view of 25 to 30° above its plane.

**The 512 rays are ours too.** They use the same ways, so the small numbers above say that the two pictures agree, not that both are
right. Two things are left out of both, and both make a rough surface at a very flat view too warm: a way counts in full although other
facets stand in its path, and a way that would go into the surface is laid along it. Computed for a wet floor of roughness 0.25 at 3°:
1.1 °C together under a hot dry sky, 0.9 in a clear night, 0.2 under clouds; at 10° 0.3 at most.

## Consequences and limits

- **The objects around a mirror are in it since ADR-0065**, as boxes, or by rays in their true shape (ADR-0067). Before that, and with `Config.bMirrorNeighbours` off, a
  mirror holds sky and ground alone: the side of a car beside a warm wall mirrors the horizon, not the wall.
- **Normal maps are not used**: ripples on water and grain in paint do not break the mirror up.
- **The roughness is the one the eye sees.** A surface is smoother to a wave 20 times longer, so this is on the careful side.
  How visible roughness maps to that at 10 µm is a choice without data.
- **The metal and the paint share one emissivity**, the thermal type's. Lacquer over metal is not modelled apart.
- **The sky's angular law is warm near the horizon** by its authors' own word, and unvalidated beyond 80° from the
  zenith. A mirror seen at a flat angle looks there.
- **No model of wetness.** A wet road is one whose material has a low roughness.
- **The energy balance is not touched**: a surface that mirrors the cold sky loses heat as before.
- **A clear coat** is not looked at: a car paint made with one mirrors by the roughness of the layer under it.
- **An emissivity of 0.99 or more**: a matt surface reflects nothing at all there (a shortcut from before), a mirroring one
  does, so turning shine on moves even a nearly rough such surface by up to about 0.5 °C.
- **Landscapes** whose material calls `MF_Thermalize` do not mirror.
- A material prepared by an earlier scene tool does not mirror until the tool has run again; it is drawn as before.
- **The mean over the lobe costs** 0.5 ms on the card at 1920 × 1080, in a street after rain whose road and cars fill two thirds of
  the picture (one workstation card of 2020, clocks held), over the one look of before. With 24 ways it is 0.4 ms, with 16 0.3, and the
  error on a floor (the worst column above) 0.12 and 0.18 °C. In a dry town, where nearly every surface mirrors a little, the 32 ways cost 0.75 ms.
  A pixel that does not mirror does not look.
- **A recording does not say which of the two laws it was made with**: `sensor_config.json` has the same keys.
- **Cost of the rest**, on one desktop computer: 0.2 ms of the game thread per sensor and capture while the thermal clock runs, none while
  it stands (four runs each way with it running, three standing, with one sensor and with four).
- **A world without a climate** has a default profile's sky, and mirrors it. The refusal for a missing sky in decision 3 is
  a guard for a sky with no usable numbers.

## Considered

- **A second render that carries the normal.** The complete answer, and what ADR-0032 named. It doubles the drawing for a
  number the first render already knows.
- **An "equivalent sky share" in B's old range.** No new range needed, but wrong by up to 4.5 °C: a radiance outside the
  range of the sky a tilted surface sees has no such share.
- **Mirroring the picture itself** (screen-space reflections). A thermal picture is not lit by the engine, and what a
  windscreen mirrors is almost never in the picture.
