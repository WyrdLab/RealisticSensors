# 0065 — A smooth surface mirrors what stands around it

> **Status: Accepted 2026-12-29 (owner) — on by default.** Adds to ADR-0060, whose mirror held the sky and the ground alone.
> The owner asked for the objects around a mirror and for the setting to be on; the choices and the figures below are the
> building session's.

## In plain terms

A wet road in front of a warm house shows the house, upside down. With ADR-0060 it showed the cold sky there, up to
the horizon, as if nothing stood beside the road. Now a smooth surface mirrors the walls, the cars and the people around
it as well.

They are mirrored as boxes, not as they are. A house front is one box, a car is a handful, a tree is a block for its
trunk and one for its crown. Each side of a box has one temperature, and what stands out of it, a cold window or a hot
bonnet, is a patch on that side. On a wet road that is what one sees; in a polished door one sees that it is a box.

`Config.bMirrorNeighbours` is on. False gives back the mirror of sky and ground alone.

## Decision

1. **A list of at most 64 boxes per sensor and picture**, packed behind the other thermal tables, which the thermal shader
   searches along the one direction a pixel mirrors. Nothing is rendered twice and no ray tracing hardware is needed.
2. **What is in a box.** A mesh is cut once into a few boxes that say how much of them is solid; the sun-table bake keeps
   them with the mesh, so a packaged game has them. Sides of a part with next to nothing behind them move in (6 % of the
   part's surface), so that a trunk is not as wide as its lowest twig.
3. **Pieces that look alike are joined**: a front made of hundreds of panels becomes one box. The ground is cut into
   squares of 20 m, each joined on its own and kept until something in it changes. What moved once is never joined.
4. **Which 64**: those that show most from the camera. What shows of a box is measured on the box itself: at four points of each
   side that faces the camera, each with a soft edge that is wider the more of the view its piece of the side fills, less what nearer
   solid boxes cover of it. So it does not jump while the camera moves, for a small box either. While more than 64 are there, a box
   fades in: it is there in full once it shows twice as much as the first one without a place, and until then what stands behind it
   shines through. Only the 256 that fill most are looked at so closely; with more, a box fades in by what the last of those fills too,
   and it hides what stands behind it only as far as it has faded in.
   A thing behind the camera that fills much of the view counts too: a bonnet mirrors it.
5. **What stands out of a box's side stays, as a patch.** A piece at least 0.5 m long and 0.25 m² large that differs from its side
   by more than 3 °C (it fades in from 2 °C) keeps its own place and temperature. At most 32 patches a box, 8 of them for the warm
   parts of an object in use (ADR-0061), and 512 in all; the largest contrast times area goes first. Only sides that face the
   camera's half of the world are asked. A window or a door set back behind the face of a wall that is one mesh with openings is
   no patch: the wall's box covers it, and it goes into the side's mean.
6. **A rough surface mirrors a soft picture.** The edge of a box is as wide as the surface spreads a ray by the time it
   gets there: three times the roughness squared, times the distance. Of the boxes on its way, a ray takes in the four that
   hold most of it.
7. **The answer does not depend on the clock**: every capture asks every component before it uses the list, and work is limited by
   counts, never by time. Two runs give the same picture.
8. **Off is the mirror of ADR-0060.** No list is built then, and the picture is that of ADR-0060 but for rounding: one mirroring
   pixel of one reference recording moved by 0.08 °C. `mirror_neighbours` in `sensor_config.json` says which it was; a recording without the key
   had none.

## How close it is

A mirrored picture worked out ray by ray from the scene's own triangles is the measure. Root mean square difference of the
apparent temperature on the mirroring surface, in °C, on two test scenes, one of them seen from two places:

| Surface (roughness 0.1, a clear night) | sky and ground alone | with neighbours |
|---|---|---|
| Wet road between cars and houses | 4.6 | 0.4 |
| The parked cars' paint and glass | 0.6 | 0.5 |
| Cars that come toward the camera | 1.0 | 0.7 |
| Wet road, seen over a bonnet | 3.1 | 0.1 |
| Parked cars, seen over a bonnet | 2.0 | 0.3 |
| Wet road before a wall with windows | 3.1 | 0.9 |

On the card it takes 0.7 ms at 1920 × 1080 on one desktop computer. On the game thread, in a city block of 42,000 pieces:
0.3 ms while nothing changes, 0.7 ms while the camera moves or 30 cars drive, 1.4 ms in a capture in which something appears
or vanishes, 1.3 ms in one in which temperatures have drifted apart enough to join a square again. Three captures cost more: a
sensor's first in that block, about 36 ms for its list; one in which a landscape came, went or moved, about 7 ms; and one in which
a single stone moved in a component of 19,000 instances, about 10.5 ms, for all of them are looked at and joined again.
These times are from before boxes faded in. Driven through a street of a large city, with 1,570 components that count and some 1,800
boxes offered a picture, the list takes more: 5.2 ms a capture (nine in ten below 5.5; in the development editor), 2.4 of them up
to the joining and 2.4 for the choice. It took 5.0 before boxes faded in.

## Limits

- **Rough mirrors were too warm until 2027-01-01**, for the sky was looked up in the one mirrored direction: on the first
  scene a road of roughness 0.3 was 2.2 °C off with neighbours and 2.8 without, one of 0.5 1.6 off with them and 1.5
  without. Since then the sky behind the boxes is its mean over the surface's lobe (ADR-0060, decision 2). That scene was not computed
  again, and the table above is from before too. The boxes' own soft edge is as it was: one even lobe in place of the true one.
- **The sky beside a box is the mean of the whole sky, the part behind the box too.** A wall hides the low, warm sky, so what is left
  over it should be colder than the mean: a wet road before a wall reads too warm, by 0.2 to 0.5 °C on the test scene, half of its error
  there. Something that hangs over the road hides the high, cold sky, and there the road reads too cold: before the test scene's bridge
  by 0.6 °C on average and up to 1.7 where it is worst, on one pixel in sixteen of that view. Until 2027-01-01 those pixels were right
  by chance, for two errors stood against each other; the view as a whole is closer to the rays than it was (0.3 °C, root mean square, and
  0.8 before). The mean over only those ways that miss the boxes would mend it; it is not built. Rays do not have this error.
- **A hole is not seen.** An open door or a gateway is part of the wall it is cut into. Nor is what stands back in one: where the
  wall is one mesh with openings, a window or a door behind its face is no patch and only shifts the side's mean.
- **Windows on several sides of one solid block** reach into each other: what a side sends between its own windows still counts those of
  the other sides. In one calculated case, a block at 12 °C with colder windows on four sides, the wall between them reads 11.5 °C.
- **A very hot thing is mirrored only up to a limit.** The reflected radiance is stored in 1024 steps from the coldest to the
  warmest thing mirrored. While nothing in the list is hotter than even steps can reach with a rounding of 0.05 °C at the air's
  temperature (56.9 °C with air of 15 °C and a sky of -60 °C at the cold end), the steps are even. For anything hotter, 640 of
  them stay as fine as that, up to 27.7 °C in this case, and the other 384 are coarser and reach on to the hot thing: at most up to
  where their rounding is 0.5 °C, again at the air's temperature. In this case that is 187 °C, and 196 °C with a cold end of 0 °C;
  what is hotter is mirrored as hot as that. (These figures are for the grey radiance model; with the 8 to 14 µm band the limit
  is 215 °C in place of 187.) A road pixel of 9 °C that mirrors with a share of 0.2 reads 54.1 °C before a thing of 150 °C, where
  54.2 °C is right. Before one of 300 °C it reads 71 °C, where 131 °C would be right.
- **More than 64 things**: the rest is mirrored as sky or ground. In the city block about one mirrored ray in
  twenty misses what it should meet.
- **A mirror image can still come quickly.** On a slow drive through a large city (2.7 cm a picture, the traffic standing) none of 299
  pictures stands out by more than 1 %, and no box changes by more than 0.07 of itself at once; before boxes faded in 9 stood out.
  On a model of four city streets with some 400 boxes each and six ways through them, 769 of 7176 pictures stood out from their
  neighbours before, and 124 do now, at the same average error. 92 of these are on the one way that leads through people and bins:
  what the camera is about to walk into hides half the street, and then nothing. Down the middle of the street it is 1 of 1196
  (before: 135), and 30 cm beside parked cars 25 (before: 103). Not measured: traffic that moves between the camera and what it hides.
- **These still come at once**: a box that is created, streamed in or cut into its parts, one the camera walks out of, a wall that
  ends at a box which comes into the list (it grows into it by up to a metre), and a warm spot of an object in use, when the part it
  lies on has half faded in.
- **Skinned bodies are one box**, and round things are boxes.
- **A mirror in a mirror** is not followed: a mirrored box shows its temperature and the sky it reflects as a matt surface.
- **A tree's crown is a block with a share of gaps**, so the sky shines through it evenly and not in spots.
- **A mesh in no sun table** is mirrored by its collision shapes or its bounds in a packaged game; the log says so once. A
  library baked before this needs one new bake.

## Considered

- **Ray tracing.** The complete answer. It needs the hardware, a second scene of the temperatures, and many rays a pixel
  for a soft picture. Since ADR-0067 a sensor can ask for it in place of the boxes.
- **Mirroring the picture itself.** What a wet road mirrors is often outside the picture, and the underside of things always is.
- **A picture of the surroundings (a cube) at the camera.** Right for a far wall, wrong by metres for a car beside a puddle.
- **Smaller squares for joining.** Half the time after a change, and a tenth of the rays wrong in place of a twentieth,
  because fronts end at each border.
