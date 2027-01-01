# 0067 — Rays show the true shape in a mirror

> **Status: Proposed — off by default.** Adds to ADR-0060 and ADR-0065: a second way to find what a smooth surface mirrors.
> The owner asked for the true shape and for things that move; the choices and the figures below are the building session's. A
> filter for the grain is the next part and not in here.

## In plain terms

A wet road mirrors the car that stands on it. With ADR-0065 what one sees there is a box, warm where the car is warm. With
`Config.bMirrorRays` one sees the car: its wheels, its windows, the gap under it; and a person who runs by is mirrored in the
pose of that same picture.

For each pixel that mirrors, the graphics card sends out rays the way light goes, looks up what they meet, and works out its
temperature as if the camera looked at it. One ray a pixel gives a grainy picture, more give a smoother one and cost more.

It is off unless a sensor asks for it, and off is the picture of before, byte for byte.

## Decision

1. **Two settings, beside `bMirrorNeighbours`.** `Config.bMirrorRays` (off) and `Config.MirrorRaysPerPixel` (1, at most 64).
   `mirrors_from` in `sensor_config.json` says what the mirrors of a recording came from: `rays`, `boxes`,
   `boxes_no_ray_tracing`, `sky_and_ground`, or `nothing` with `ShineStrength` 0. Rays need `bMirrorNeighbours`: off, it means
   "sky and ground alone" as before.
2. **A computer that cannot trace rays shows the boxes**, and its log says so once. Nothing else changes, so one set of
   settings runs everywhere, and a recording says which it has. "Cannot" is what the engine itself asks before it makes its ray
   tracing scene for a capture, its console variables included, and a setting under which that scene holds Nanite's own
   triangles (`r.RayTracing.Nanite.Mode` other than 0), which the table below does not know.
3. **The pixel hands over, the rays answer.** In the thermal pass a mirroring pixel writes its roughness (after the rain) in
   channel B, where the mirrored radiance goes, in the same two ranges; emissivity and temperature stay where they are. After
   the see-through surfaces are drawn three compute passes follow in the same render: one finds each such pixel's place and
   its mesh's normal by the camera's own ray, one sends the rays, one writes the mirrored radiance where the roughness was.
   Between the last two lie what a filter needs: what each pixel's rays brought back, how far that was, normal and distance.
4. **What a ray meets is worked out by the code that draws it** (`RsThermalSurfaceAt` in `ThermalSide.ush`, one function for
   both): the value line, sun and shade, rain, warm spots and prints, noise. Only what a pixel gets from its own material is
   looked up: the line by the object's number and the mesh section, in a table that follows every change of an object,
   and the triangle in the engine's own buffers of this picture. So a mirror image is never a picture late.
5. **The rays follow the surface's roughness** (the visible normals of a GGX surface), not the soft edge of ADR-0065 nor the
   simpler blur of ADR-0060's sky.
6. **The same frame number gives the same rays, and nothing is kept from one picture to the next.** Two runs give the same
   picture. An average over time would need a history, and a mirror image that lags.
7. **The scale of the mirrored radiance takes in everything that is drawn**, by the value lines: a ray can meet any of it. The
   scale of the boxes knows only what is in the list. Only while rays are on.
8. **The material-type picture sends no rays**: it holds no mirrors.
9. **The engine is asked only for the thermal render, and put back.** It builds its ray tracing scene for a capture only if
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
| grain of one picture, 1 ray a pixel | 1.63 | 0.29 | 0.69 |
| grain of one picture, 64 rays | 0.20 | 0.04 | 0.09 |

One ray a pixel is as right on average as 64: their means differ by 0.01 °C at most.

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
| 1 ray a pixel: more than that | +1.0 | +1.1 |
| 2 rays | +1.3 | +1.4 |
| 4 rays | +1.9 | +2.2 |
| 16 rays | +5.2 | +6.4 |
| of it, whatever the number of rays: the engine's scene and its animated meshes | 0.3 | 1.0 |
| the pixels' own places and normals, and the writing into the picture | 0.5 | 0.5 |
| saved: no pixel searches the boxes | -0.3 | -0.9 |
| the rays, 1 / 2 / 4 / 16 a pixel | 0.4 / 0.7 / 1.3 / 4.7 | 0.5 / 0.8 / 1.6 / 5.8 |

The whole capture, timed from outside, gives the same within its own scatter of 1 ms. Every camera with rays has
the engine build its scene again. A first version took 64 MiB more video memory; not measured again.

## Limits

- **Direct3D 12 alone, so Windows alone.** On Vulkan, and so on Linux, the mirrors show the boxes. The shaders do not compile there:
  the engine fills the table that names the triangle a ray met for Direct3D and not for desktop Vulkan, and gives compute shaders
  bindless buffers there only if the project asks. A project with `r.RayTracing` compiles them whether a sensor uses rays or not, and
  one that fails stops its package, so they are left out of every platform on which they were not proven, Metal too.
- **Grain.** It shows most on rough, wet ground before something warm. Until there is a filter: more rays. Four times as many
  halve it.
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
- **The mean of a rough mirror is not that of the boxes**: where a wet road mirrors nothing but sky the two differ by 1.6 °C,
  root mean square, for the boxes use ADR-0060's simpler blur of the sky.
- **A crease that a ray meets is not warmer** than what is round it, as a pixel's is.
- **Where the camera's ray and the picture do not meet the same surface**, at some edges and where a mesh is coarser for rays,
  the pixel's place and normal come from the depth, so a rounded surface is flat there.
- **Not tried**: a city, terrain with things on it, several cards, a packaged game.

## Considered

- **The engine's own reflections.** They mirror colours. The thermal picture would have to be a second scene of its own.
- **A ray's answer from the picture.** What a wet road mirrors is often outside it, and the underside of things always is.
- **An average over several pictures** for the grain: see decision 6.
