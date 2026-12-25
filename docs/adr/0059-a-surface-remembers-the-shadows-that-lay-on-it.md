# 0059 — A surface remembers the shadows that lay on it

> **Status: Proposed 2026-12-25 — built on a work branch for review, off by default.** The physics and the number of
> kept maps were given to the building session by the session that planned it; where a choice below is the building
> session's it says so.

## In plain terms

A thermal camera sees where a car was parked: the ground it shaded stays cool for hours. It sees the opposite too: a
place that a shadow has just reached is still warm. The plugin drew the shadow of this instant alone, at its full
depth at once, so a shadow moved over the ground like a lamp's.

Now, when a sensor asks for it, the plugin keeps up to 11 sun shadow maps of the past 7.7 hours beside the live one.
Each pixel's sun pattern is the sum of the patterns of those times, each weighted by how much of the surface's answer to
that time is still there. Heavy ground remembers for hours, a thin sheet for minutes.

## Decision

1. **The sum.** The shader's sun pattern (ADR-0026) becomes, over the kept times `k`,

   ```
   sum of w_k · alpha · SolarGain_C · Sun_Visibility_k · (saturate(N·Sun_k) · Shadow_k − PatternMean_k)
   ```

   Every term has mean 0 over the surface, so the level (the surface's average, which the solver marches) stays as it is.
   The absorption detail (ADR-0058) takes the same sum per unit of `alpha`.
2. **The weights come from the surface's step response** `R(t)`, the share of its final answer reached `t` seconds after
   the sun on it changed. On ground (`GroundThermalInertia_tiu` above 0): `1 − exp(x)·erfc(√x)`, `x = t·(H/P)²`, the
   surface of a thick solid (Carslaw & Jaeger, §2.7); `H/P` is read out of the level's own time constant. Without ground:
   `1 − exp(−t/tau)`. `w_k` is the integral of `R'` over a hat function around the kept time, and with the time before the
   oldest map the weights sum to 1. **The live map never weighs less than it does when the newest past map is 5 minutes
   old** (0.18 on asphalt); what it lacks comes out of that map. What moves is in the live map alone, and without this
   floor its shadow went out every 5 simulated minutes, when a new map took the live one's weight over at age 0. A new map
   that comes in when the newest is exactly 5 minutes old weighs nothing. At coarser steps it has a small weight, harmless
   for what stands still: the new map equals the live one there.
3. **The time before the oldest map** (0.2 of the whole on asphalt) is a term of its own, with the oldest map's sun
   direction and the mean sun of its own hours (`SunBeforeOldest`). It is in shade only where every kept map with a sun on
   the surface shows shade. With the oldest map's sun or its shadow instead, a parked car's patch grew deeper again two
   hours after the car had left (0.6 °C in one step), when the oldest map came to be one that held the car.
4. **Kept maps** (`URsThermalShadowHistory`, one per world, shared by its sensors that have the switch on). While the
   simulated clock runs a new map is taken when the newest is 5 minutes old, and the older ones are thinned toward the ages
   5, 12, 22, 35, 55, 80, 115, 165, 235, 330 and 460 minutes. They lie in one atlas, 1024 × 1024 texels each over the live
   map's 210 m. **Where a past map says nothing, the live map's shadow stands for it, no deeper than the instant shadow**:
   outside its footprint, and where it could not be rendered though its sun was up. Taken as lit, a camera that jumped
   showed shadows at a third of their depth. Taken with each past sun's own strength, a shadow of minutes took the noon sun
   away late in the day. So the shade of all such maps together, and of the time before the oldest where one of them is
   among those that decide on it, is held to what the live map's own share, and the shade the other past maps do show,
   leave of the instant shadow.
5. **A past nobody saw is assumed**: the geometry that stands there now, along the sun driver's path, or under the sun as
   it stands where no driver aims it. That is so at the first capture, after the clock was set, solved or marched, after
   more than an hour between two captures, and where the sun was turned while the clock stood still. Small steps add up:
   the hour is compared with the thermal seconds since the last map or the last assumed past, and the sun with where it
   stood when the clock last ran. Allowed is a difference of a minute and 0.4 of the seconds that ran: the hour is a 32-bit
   number, which loses a third of the steps of a clock that runs in steps of 0.01 s after 16:00. The log says it once.
   **Where an outside owner holds the time and the physics runs on world seconds, hour and seconds are two clocks.** There
   they are compared since the last capture: a leap of the hour by more than a minute between two captures is noticed;
   smaller steps are not, and are not added up. The ages of the maps count world seconds there, so under a day that the
   owner runs faster an assumed past has its suns closer to the present one than they were.
6. **What moves.** A component that moved since the last map, and an animated figure, stays out of a new map; a parked one
   is in it, and the maps that hold it stay when it leaves. One that was taken for parked in an assumed past and moves
   within 5 simulated minutes was passing: the past is assumed again without it, and the next map, which may come before it
   has moved a centimetre more, leaves it out too. A skeletal mesh that nothing animates
   counts as a rigid object (building session's choice: imported cars are skeletal meshes). What is not drawn, a hidden
   actor's parts among it, does not count at all. A movable object that is no surface to the thermal camera
   (`RS_ThermalNotSurface`, an effect) is not followed, and stays out of every past map: where it is opaque its shadow is in
   the live map only, at about a fifth of the instant depth, moving or parked. In an otherwise still scene under a sun
   without a path the live map stands for the whole past, and it has the full instant shadow.
7. **A surface that moved within the kept times** has the sun of this instant alone: its points were elsewhere then. The
   mark is a quarter added to the object's row number in its custom primitive data, so it costs one write of one float
   when it changes, and no slot of its own.
8. **Folded on the CPU.** A value line carries one gain per kept time, one for the time before them and one sum of the
   means; the shader skips a gain of 0. A map whose sun and scene are the present ones is read from the live map, which is
   finer.
9. **Off is the picture of before, byte for byte**: nothing is rendered, written or marked, and the shader's loop is
   behind a branch on the value line.

## Consequences and limits

- **Accuracy**, against the exact answer of a thick solid. In a model, over 250 random shadows: on asphalt 0.6 °C rms, 1.4
  at the 95th percentile, 2.4 at most (the shadow of the instant: 6.2, 14 and 38); on concrete and on dry soil 0.6 rms.
  In the engine, over the road pixels of the test street that a tree's or a parked car's shadow crossed in a day:

  | °C | rms | 95th percentile | maximum | shaded pixels ever off by more than 1.5 | by more than 3 |
  |---|---|---|---|---|---|
  | as built | 0.58 | 1.1 | 7.8 | 18 % | 1.7 % |
  | without the live map's floor, the oldest map standing for all time before it | 0.62 | 1.2 | 7.8 | 18 % | 11 % |
  | the shadow of the instant | 3.9 | | 16 | | |

  **The aim, 1.5 °C everywhere, is missed at a shadow's rim**, where a map's texel or a few minutes decide between sun
  and shade. These are errors against a model; no measurement of a real surface was compared.
- **A still scene under a stopped clock shows the instant shadow (to 0.06 °C) only where nothing aims the sun along a
  path**: the live map then stands for every past map. With a sun driver the past is assumed along its path, the past maps
  are read, and the picture is the remembered one, not the instant one. Without a path too the past maps are read once
  something in the scene has moved, and pixels within about 2 of a shadow's edge can then differ by several degrees: 973 of
  337,533 on the test street under a noon sun, half of them by more than 1.3 °C, the worst by 8.9.
- **A patch can still deepen a little when maps are exchanged.** Over the two hours after a parked car had left, the
  patch's mean never deepened by more than 0.04 °C in one step (15:00 to 17:00), single pixels at its rim by up to 0.75.
- **A patch can warm in one step, late in the day.** A car that stood since before the oldest map leaves the time before it
  in shade too, until the first map without the car comes. In a model of a car that leaves at 17:00 that step is 1.1 °C on
  asphalt and 2.3 on concrete.
- **The shade under a moving thing is about a fifth of the instant one** (4.7 °C where that has 22, 11:00 to 11:40), however
  fast it moves: the live map's floor. Under a fast car the true value is smaller. This holds inside the past maps'
  footprints only: outside them the live shadow stands for the past, and a moving thing's can be as deep as the instant one.
- **An object that stood when the past was assumed and moves within 5 simulated minutes of that is taken for passing**: the
  past is assumed again without it, and it leaves no patch. So a real-time recording shorter than 5 minutes shows no
  patch of a car that drives off. Such a move renders 11 maps in one frame (their cost: below).
- **Under a stopped clock no map is taken**, so an object moved or spawned after the first capture keeps a shadow of about a
  fifth of its depth for as long as the clock stands.
- **The first minutes after a shadow has moved off** are answered too fast: the live map holds everything until the first
  kept one, 5 minutes back. In the model a place on asphalt that came into the light just before a new map was due reads up
  to 7 °C warmer than the exact answer at that moment, 3 after 2 minutes and 1 after 10.
- **Nothing is left 7.7 hours after sunset**: every kept time is then a night one.
- A time constant of a few minutes (a thin sheet) is not resolved by maps 5 minutes apart.
- The past maps' texel is 20 cm, the live one's 10 cm: a past shadow narrower than that is lost, and one's edge is
  a texel wide.
- One 48 MB atlas in the process while a sensor has the switch on: a second world of the same process draws the shadows
  of the instant, with a Warning. The footprint follows the first sensor that switched it on.
- A map whose footprint the view has left by more than a quarter is rendered again from the present geometry: what was
  parked there and has gone is forgotten. That is one map a capture, 11 in all after a jump. **Until then, and for good for
  a second sensor that looks somewhere else, the live map's shadow stands for the past.** It is never
  deeper than the instant shadow, but for shade that kept maps do show there, and too deep where the shadow moves: it fades in and out with the live one and
  leaves no trace. Medians over the test street's shaded road, °C:

  | hour | instant shadow | second sensor, 150 m from the first | a history built there |
  |---|---|---|---|
  | 14:15 | 20.0 | 17.4 (under the tree 15.4) | 15.3 (under the tree 9.1) |
  | 17:00 | 6.6 | 6.6 | 1.9 |
  | 17:50 | 1.0 | 1.0 | 0.7 |

  The first capture after a jump of 150 m reads the same at 14:15 and at 17:00. Some of the maps may hold such a place: a
  footprint reaches farther along the ground under a low sun, and the first sensor's maps of about 15:00 to 16:15 held
  the street. Their shade counts against the instant shadow, not on top of it. 86 of 46,586 shaded pixels were deeper than
  the instant shadow at 17:00, by 0.4 °C at most, each where a history built there is deeper too; none after the jump.
- An instance of an instanced mesh that moves is not noticed, nor is an object of static mobility that is hidden or shown
  at run time, unless it is animated.
- **Cost** on the test street at 1920 × 1080, one desktop card with its clock held, medians of 3 runs: 0.1 ms of GPU time a
  frame (7.1 without). A frame that renders one map: 0.4 ms of GPU time and 5 ms of render thread more. A frame that
  renders all 11: 4.5 ms of GPU time and 21 ms of render thread more, and 1 to 5 ms longer as a whole. A scene with more
  to draw into a shadow map pays more.
- **Not measured**: a scene with many moving objects, a map larger than the footprint seen from the air, a second graphics
  card, and any real surface.
- A surface that is pinned, fixed, textured or reads the air has no memory, nor has an actor whose temperature is held.
- Landscapes drawn by the plugin's own functions (`MF_Thermalize`) do not go through this shader and have none. A
  landscape drawn by an ordinary prepared material has it.
- DEBT: `sensor_config.json` names the switch only while it is in force (the comment at the line says why, and what the proper
  version is).

## Considered

- **One exponential filter per pixel, in a texture.** Cheap, but it lives in one camera's pixels: it is lost when the
  camera turns, and two cameras disagree about one road.
- **A level per texel of the ground.** The true answer, at a memory and a cost no real-time camera pays.
- **Pushing the lookup out along the surface's normal** against self-shadowing, as the live map does: at a texel twice the
  size it moved every past shadow 0.3 m · cot(sun height) toward its object, 1.6 °C rms on the test street against 0.6
  with the depth of the surface's own plane at each texel, which is what is built.
