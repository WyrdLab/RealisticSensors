# 0067 — Rays show the true shape in a mirror

> **Status: Proposed — off by default.** Adds to ADR-0060 and ADR-0065: a second way to find what a smooth surface mirrors.
> The owner asked for the true shape and for things that move; the choices and the figures below are the building session's.

## In plain terms

A wet road mirrors the car that stands on it. With ADR-0065 what one sees there is a box, warm where the car is warm. With
`Config.bMirrorRays` one sees the car: its wheels, its windows, the gap under it; and a person who runs by is mirrored in the
pose of that same picture.

For each pixel that mirrors, the graphics card sends out rays the way light goes, looks up what they meet, and works out its
temperature as if the camera looked at it. A few rays a pixel give a grainy picture. So each pixel also takes in what the rays of
the pixels around it brought back, as far as they look the same way; that leaves about a thirteenth of the grain on a wet road.

It is off unless a sensor asks for it, and off is the picture of before, byte for byte.

## Decision

1. **Two settings, beside `bMirrorNeighbours`.** `Config.bMirrorRays` (off) and `Config.MirrorRaysPerPixel` (1, at most 64).
   `mirrors_from` in `sensor_config.json` says what the mirrors of a recording came from: `rays`, `rays_no_filter` (decision 7),
   `boxes`, `boxes_no_ray_tracing`, `sky_and_ground`, or `nothing` with `ShineStrength` 0. Rays need `bMirrorNeighbours`: off, it
   means "sky and ground alone" as before.
2. **A computer that cannot trace rays shows the boxes**, and its log says so once. Nothing else changes, so one set of
   settings runs everywhere, and a recording says which it has. "Cannot" is what the engine itself asks before it makes its ray
   tracing scene for a capture, its console variables included, and a setting under which that scene holds Nanite's own
   triangles (`r.RayTracing.Nanite.Mode` other than 0), which the table below does not know.
3. **The pixel hands over, the rays answer.** In the thermal pass a mirroring pixel writes its roughness (after the rain) in
   channel B, where the mirrored radiance goes, in the same two ranges; emissivity and temperature stay where they are. After
   the see-through surfaces are drawn four compute passes follow in the same render: one finds each such pixel's place and
   its mesh's normal by the camera's own ray, one sends the rays, one takes the grain out, one writes the mirrored radiance
   where the roughness was.
4. **What a ray meets is worked out by the code that draws it** (`RsThermalSurfaceAt` in `ThermalSide.ush`, one function for
   both): the value line, sun and shade, rain, warm spots and prints, noise. Only what a pixel gets from its own material is
   looked up: the line by the object's number and the mesh section, in a table that follows every change of an object,
   and the triangle in the engine's own buffers of this picture. So a mirror image is never a picture late.
5. **The rays follow the surface's roughness** (the visible normals of a GGX surface), as ADR-0060's sky does, and not the soft
   edge of ADR-0065. Up to roughness 0.01 a surface is a perfect mirror: all its rays go the one way. Drawn from
   even so narrow a lobe, one ray in 16,000 went more than a degree astray, a single wrong speck.
6. **Sky and ground are not left to the rays.** The sky's law is known and smooth, so 32 fixed ways over the lobe, the same in
   each pixel, give its mean. It is the mean that a picture without rays has (ADR-0060, decision 2: one function), so a pixel not worth
   a ray shows the same sky as one beside it that sends some. A ray then brings back only how much more or less than the sky behind it the thing it met sends, and
   nothing where it met nothing. Most of the grain of a wet road was the sky's own, and is never made.
7. **The filter takes the rays of the pixels around**, 7 x 7 of them, each by how dense this pixel's lobe is the way the other
   one's mirror points, by how alike they are in roughness, and by a bell 2 pixels wide. It reaches no further than the lobe is
   wide in pixels, so a smooth surface is filtered less and a perfect mirror not at all; what lies out of the pixel's plane
   counts nothing. In a parallel view the lobe is taken as wide as it is 2 m from the surface: there the pixels of a floor all
   look the same way, however far the camera is. What the other rays met has no say, so the mean stays and
   a warm thing is not filtered away. The rays themselves are spread so that those of neighbours fill the lobe together (the
   engine's scrambled Sobol sequence along a curve). It is always on with the rays; `rs.Debug.MirrorFilter 0` leaves the grain
   in for a comparison, and `mirrors_from` says so.
8. **The same frame number gives the same rays, and nothing is kept from one picture to the next.** Two runs give the same
   picture. An average over time would need a history, and a mirror image that lags.
9. **The scale of the mirrored radiance takes in everything that is drawn**, by the value lines: a ray can meet any of it. The
   scale of the boxes knows only what is in the list. Only while rays are on.
10. **The material-type picture sends no rays**: it holds no mirrors.
11. **The engine is asked only for the thermal render, and put back.** It builds its ray tracing scene for a capture only if
   the capture allows it, keeps its view state, and its view says that a plugin lights it (the one private header of the
   engine, in one file). The occlusion tests that come with a view state are off: every render ignores their answers, and
   the render thread waited for the card to give them (0.4 ms on the card in one scene).

## How right it is

Measured on the test maps, 1280 × 720, °C of apparent temperature:

| | wet road | dry car paint | wet car paint |
|---|---|---|---|
| 512 rays against a separate first version's 256, the change that rays make: mean | 0.00 | 0.00 | 0.00 |
| the same: root mean square | 0.13 | 0.06 | 0.07 |
| of it the grain of both explains | 0.12 | 0.02 | 0.05 |

These are from before the filter, which is measured against the mean of 1024 rays a pixel without it, root mean square:

| | wet road | dry car paint | wet car paint |
|---|---|---|---|
| 1 ray a pixel, no filter | 1.62 | 0.29 | 0.68 |
| 4 rays, no filter | 0.54 | 0.10 | 0.26 |
| **1 ray, filtered** | **0.13** | **0.08** | **0.08** |
| of it the same in every picture | 0.05 | 0.03 | 0.02 |
| within 20 pixels of where things touch the road | 0.24 | 0.13 | 0.11 |
| within 20 pixels of the outline of the car's image | 0.17 | 0.12 | 0.11 |
| from one picture to the next | 0.16 | 0.11 | 0.10 |
| 2 rays, filtered | 0.09 | 0.05 | 0.05 |
| 4 rays, filtered | 0.07 | 0.04 | 0.04 |

At 1920 × 1080 the figures are the same within 0.01, near things and outlines within 0.02. What is left on a wet road shows as spots
two to three pixels wide that change from picture to picture. A perfect mirror's pixels stay as they were without the filter.

- **A thing that moves stands right in the same picture.** Under a perfect mirror a moved box, a moved instance of an
  instanced mesh and a mesh bent by its bones are where the mirror images of their corners are, no pixel wrong, in the first
  picture after each moved (a band of two pixels along the outline is not judged). On the wet road of stage S23 the car's
  mirror image stands within half a pixel of where a camera under the ground sees the car. One picture late it would be about
  150 pixels off: so far the car's near side was moved.
- **So it is with what is hidden, shown, made, destroyed, or given another material or tag**: right in the next picture.
- **Car glass mirrors too**: a side window shows the person in front of it, where the boxes show a slab of four times the size.

## What it costs

On the card, one camera at 1920 × 1080, one workstation card of 2020 with its clocks held, medians in ms:

| | a street after rain | a town with five cars |
|---|---|---|
| with boxes, the thermal render's named passes | 1.3 | 3.3 |
| 1 ray a pixel: more than that | +2.1 | +1.9 |
| 2 rays | +2.4 | +2.3 |
| 4 rays | +3.0 | +3.0 |
| of it, whatever the number of rays: the engine's scene and its animated meshes | 0.3 | 1.0 |
| the pixels' own places and normals, and the writing into the picture | 0.5 | 0.5 |
| saved: no pixel searches the boxes | -0.3 | -0.9 |
| the rays, 1 / 2 / 4 / 16 a pixel | 0.4 / 0.7 / 1.3 / 4.7 | 0.5 / 0.9 / 1.6 / 5.8 |
| the mean of sky and ground, whatever the number of rays | 0.4 | 0.3 |
| the filter, whatever the number of rays | 0.7 | 0.5 |

Since 2027-01-01 the picture with boxes takes the mean of the sky too (ADR-0060) and costs more, 1.8 and 4.0 ms; the picture with rays
costs what it did. So 1 ray a pixel is now +1.8 and +1.2 over the boxes. The other rows are as measured before.

The whole capture, timed from outside, gives the same within its own scatter of 1 ms. Every camera with rays has
the engine build its scene again. A first version took 64 MiB more video memory; not measured again. The filter's two pictures add
16 MB at this size (computed).

## Limits

- **Direct3D 12 alone, so Windows alone.** On Vulkan, and so on Linux, the mirrors show the boxes. The shaders do not compile there:
  the engine fills the table that names the triangle a ray met for Direct3D and not for desktop Vulkan, and gives compute shaders
  bindless buffers there only if the project asks. A project with `r.RayTracing` compiles them whether a sensor uses rays or not, and
  one that fails stops its package, so they are left out of every platform on which they were not proven, Metal too.
- **Some grain is left.** It shows most on rough, wet ground before something warm, near where that stands. Twice the rays leave
  about two thirds of it.
- **The mean of sky and ground is off by 0.05 °C**, root mean square, on a wet road, a little too cold far away: 32 ways are not
  all of them. Elsewhere it can be more. Computed for a clear sky: 0.1 °C on a smooth wet floor of roughness 0.1, and on a hot dry day
  0.12 °C on tilted paint and 0.26 °C on bare metal, the worst hundredth of the pixels 0.3 to 0.75 °C.
- **The filter makes a mirror image a little softer where its lobe is a few pixels wide**: on a floor of roughness 0.05 to 0.1 the
  error near the outline is 0.05 °C of blur beside 0.1 °C of grain.
- **At the very foot of a hot thing on a smooth floor the filter can be worse than one unfiltered ray.** Computed for the last 30 cm
  before a cube, roughness 0.1, in shares of the step between the cube and the sky: 6.9 against 3.0 % at 640 × 512, 6.2 against 3.8 %
  at 1280 × 720. On a wet road it is two to three times better there. Measured at the feet of the car and the wall of stage S22 at
  640 × 480, whose steps are smaller: 0.32 against 1.27 °C on the wet road, 0.10 against 0.18 °C with the floor's lobe set to
  roughness 0.1.
- **From far away with a narrow lens the filter blurs the image of an almost smooth surface** about as much as one ray leaves
  grain: computed for a lens of 13 degrees at 60 m and roughness 0.02 to 0.05. A perfect mirror stays sharp, and a wet road gains.
- **Rays need `ShineStrength` above 0 and material mode**, as every mirror does.
- **The engine leaves things out of its ray tracing scene**: what is farther than 300 m and what fills less than a degree, by its
  default settings. They are mirrored as sky or ground.
- **Animated meshes are left out of it with `r.RayTracing.Geometry.SkeletalMeshes` at 0**, as the engine's Global Illumination
  quality Medium sets it: no mirror shows a person then. The log says so once.
- **What has no component is mirrored as plain ground**: the meshes of a packed level that the engine draws without one. The boxes
  do not list them either.
- **A bent mesh is mirrored with one material**, the first of its slots, where it has several levels of detail (a mesh along a
  spline, one that its material moves): its triangles do not say which level they are of.
- **Terrain is not in the table.** A ray that meets it brings back the ground's radiance, as a mirror that looks down has it
  without rays.
- **A ray reads no texture of a material.** A temperature picture of a material's own is mirrored as the middle of its range, and a
  surface's colour as its mean. A leaf with holes is met as if it had none (read in the engine's source, not measured).
- **A mirror in a mirror is not followed**, as in ADR-0065.
- **Where a rough mirror shows a thing, rays and boxes differ**, in its shape and in how soft its edge is (ADR-0065). Where it shows
  nothing but sky and ground they are alike since 2027-01-01; before, a wet road was 1.6 °C warmer with boxes, root mean square.
- **A crease that a ray meets is not warmer** than what is round it, as a pixel's is.
- **Where the camera's ray and the picture do not meet the same surface**, at some edges and where a mesh is coarser for rays,
  the pixel's place and normal come from the depth, so a rounded surface is flat there.
- **Not tried**: a city, terrain with things on it, several cards, a packaged game.

## Considered

- **The engine's own reflections.** They mirror colours. The thermal picture would have to be a second scene of its own.
- **A ray's answer from the picture.** What a wet road mirrors is often outside it, and the underside of things always is.
- **An average over several pictures** for the grain: see decision 8.
- **A filter that weighs each neighbour's ray by the place it met**, as seen from the pixel: the usual way. Near the foot of things
  it was three times further off on average than the lobes' likeness (in a model of both on recorded rays), for a place that is
  near is seen from each pixel in another direction. It also costs more with each ray.
- **More rays in place of a filter**: 4 rays without it cost about as much as 1 ray with it, and leave four times its error on a
  wet road.
- **Evenly spread rays alone**: with one ray a pixel no less grain, with four a third less. With the filter they take a fifth of
  what one ray leaves.
