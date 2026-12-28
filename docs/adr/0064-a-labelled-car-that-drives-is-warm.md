# 0064 — A labelled car that drives is warm by itself

> **Status: Accepted 2026-12-26.** Adds to ADR-0061, which left open whether a label makes a car one in use, and to
> ADR-0062: a recipe names the labels it stands for. What a tag, a component or `set_thermal_use` says stands as it did.

## In plain terms

To have a warm car in the thermal picture you had to put a tag on it (`RS_ThermalUse=Car`). A scene that is recorded for
segmentation has its cars labelled already, and whether a car drives can be seen. So now a car that is labelled `Car` and is
seen to drive is warm where a driven car is warm: tyres, brakes, bonnet, exhaust. Nobody has to say anything.

A car that never moves stays as it is, cold: nothing tells whether a car that stands was parked a minute or a week ago. A car that
stops keeps its engine running for two minutes, as in a queue at a red light, then it goes off and the car cools.

One car is kept out by the tag `RS_ThermalUse=off`, all of them by `bWarmLabelledVehicles=False` in the project's ini.

## Decision

1. **A recipe names the labels it stands for** (`FThermalUseRecipe::ForLabels`). The plugin's `Car` says `Car`; nothing else of the plugin claims a label. A
   project's recipes are asked before the plugin's, by label as by name. The class is the one segmentation gives the actor's meshes
   (ADR-0051), compared by its name in the world's class list; upper and lower case are the same. A project's recipe that takes the name of one of the plugin's takes its labels
   too: a `Car` of the project's with an empty `ForLabels` warms no labelled car. A recipe edited while the world plays counts from the next step on.
2. **A labelled car is only watched until it drives.** It has no component, no heat line and no other pixel. From when it drives it has what the tag
   `RS_ThermalUse=<recipe>` would give it, settled at the speed it was seen at, as if it had driven so for long. That speed is the one of its first second: a car sets off
   slowly, and a script moves it by fits and starts.
   This is on by default, so a car that is only *placed* must stay cold, and a few cold pictures at the start of a drive are the price. **It drives once it has made five even moves in a row, or ten uneven ones,
   that go on as a car's do, and stands half a metre or more from where they began**, straight across and not along its way:
   - each goes on in about the direction of the one before, in the world and on the car itself, and away from where the row began (within 37 degrees each);
   - faster than 3 km/h, which is slower than a walk, and no faster than 250 km/h;
   - along the model's longer side, forward or back, where the model has a longer one;
   - two moves are even when the second goes at the speed of the first within a factor of 2.1, and either the speed or the way is the same within 1.5 (frames of uneven length change one of the two alone);
   - what is shorter than 10 cm is no move yet: short steps are added up.

   *Why ten uneven ones count too:* a script that moves a car while a recording makes every fifth frame a long one never makes five even moves in a row; such cars stayed cold. Places taken at random
   may be even by chance, but ten of them do not lie one after the other in one direction. Any other move begins the row again. The first move of all is not counted: it may be the one that puts the car on its mark. Up and down do not count: a car drops onto its wheels when the
   game starts. A move is measured over the time since the one before it, so a script that moves a car some times a second drives it.
   - **From which picture on.** A car at a steady speed is warm in the **sixth picture** after it set off, at 10 as at 30 pictures a second, where a picture's step is at least 10 cm; where it is less, after
     50 cm to a metre (40 km/h at 120 a second: the 11th). One that sets off gently, to 40 km/h in two seconds, is warm in the 8th picture at 10 a second, the 22nd at 30 and the 84th at 120, that is within a second. A car that
     drove already for these few steps when the recording starts is warm in its first picture.
   - **A render that starts together with its sequence** so has five or more cold pictures first, and then the car is warm at once. Let the sequence begin some pictures earlier than the recording, or tag
     the car. A car that the sequence spawns is seen a step later still.
3. **The engine idles for two minutes** of the thermal clock after the car last moved (`LabelledVehicleIdle_min`), then it goes off; when the car drives again it runs
   again. The switch falls inside a long thermal step where it is due, so one step of an hour gives what small ones give. A tagged car keeps its rule:
   its engine is what its tag says. A car is under way until a second of the world has passed without a move, so a script that moves it now and then does not switch the engine off between two moves,
   however fast the thermal clock. When the engine is off and no spot is warmer than what is around it any more, some hours later, the car gives its heat line back and is watched again as at first.
4. **What somebody says goes before the label**: a tag, a component placed by hand, `set_thermal_use`. A tag that is refused counts too: its writer
   wanted something, and the Error says what is wrong with it. `RS_ThermalUse=off` is new. It also silences a component made by hand, while it is there.
   A call of `set_thermal_use` that only reads changes nothing. When nobody speaks for a car any more (its tag or its component is taken away, a stage's clear included), its label counts again.
   - **A part that is an actor of its own is no car.** A wheel or a door that carries the label and is attached to an actor that is such a vehicle, or has a tag or a component for heat from use, is not watched: the body
     is the car. A car on an actor that only carries it along is one.
5. **Which way round.** The parts the model names say it: from its rear wheels to its front ones (`wheel_front_left`, `WheelFL`, `Wheel_R_R`), else the way that puts a
   hood in front and an exhaust behind. A model that names nothing points the way it drives, along the nearest of its four axes. Each metre counts by its speed, and it is turned round
   only while it goes on the other way for two metres or more, so a car that
   backs out of its place slowly is turned round some metres after it drives off, its warmth kept part by part; until then its bonnet is at its tail. One that goes to and fro by less is not turned. The log says label, speed, front, why, and
   which parts were guessed, in one line a car, and again when it is turned.
6. **On by default** (owner). A project switches it off by `bWarmLabelledVehicles=False` under `[/Script/RealisticSensors.ThermalWorldSubsystem]`.

## What is seen as driving

The place of the **actor** is what counts, once a step of the world.

| Moved by | Seen |
|---|---|
| a Level Sequence | yes; it moves its actors before the watch looks, in the same step. Easing in, a bend and reversing are drives too |
| physics, where the body that moves is the actor's root | yes |
| a script or `set_actor_transform`, some times a second | yes, at the speed by the world's own clock. That clock falls behind the wall clock where a frame takes longer than 0.4 s, and a script that goes by the wall clock then drives too fast. If a script's time runs another way, tag the car with `speed=` |
| a script, less than once a second of the world's clock | no: each move is a start of its own. Each `set_actor_transform` takes a frame, so a script that moves many cars in turn while frames are slow gets here (four cars at 0.3 s a frame: 1.5 s between two moves of one). A Level Sequence, or the tag with `speed=`, does not |
| a script that puts the car on its mark, in one call or in some | no |
| anything that puts it somewhere else in every picture (randomised scenes) | no. Once in about 250 000 pictures random places on one line pass for a drive; places spread over an area did not in 400 000 |
| a body that trembles, a turn on the spot, a push to the side | no |
| a car carried by a truck or a train | yes, wrongly: `RS_ThermalUse=off` |
| a child component or a bone (an animation whose root bone walks away from its actor) | no |
| anything while the world is paused | no |

The thermal clock is not asked whether a car drives. With that clock frozen nothing warms or cools, so a car that sets off from rest keeps the warmth of the speed of its first second: one that reaches
50 km/h in eight seconds has tyres as at 8 km/h for the whole recording, and its engine idles for ever once it stopped. Let the thermal clock run, or give the car the tag with `speed=`.

An actor that comes late, spawned or in a streamed level, is watched from the next step on; so is one that gets its label later, if RS is told of it
(`set_actor_tags`, a rescan). An actor that is labelled as something else loses its heat. An actor taken from a pool and put elsewhere has
jumped, which is no drive; the warmth it had stays with it, and cools. With the thermal physics off (`bEnablePhysics`) nothing is watched; every label is read when it comes on again.

**Many instances of one mesh** (an instanced car park): heat lies on an actor, and all instances are one actor's, so they are left out. The log says how many such
actors there are.

**What the watch costs:** 500 labelled cars that stand add 0.008 ms to a frame of the game thread, measured in the editor on one machine, and nothing on the
graphics card. A car that is warm costs what a tagged one costs (ADR-0061): 20 driving cars added 0.7 to 0.9 ms to a frame of the game thread and nothing measurable on the card, in a game with one thermal
camera. That figure is weak: the median of ten pairs, which lay between 1.7 ms less and 1.4 ms more, with the card's clock not held. Following where they drive is 0.001 ms of it. A car keeps
its heat line from when it first drives until it is cold again, so what counts is how many cars have driven in the last hours, not how many drive now.

## Not known, and limits

- **The two minutes are a choice**, not a measurement. No source was found for how long engines idle at a stop.
- **What counts as driving is a choice**, tried on a model of drives and of things that are none, and on cars moved by a script and a sequence, not on recorded traffic. A car that brakes or turns harder
  than the rule allows between two moves is seen some pictures later; one that never goes six pictures without a stop or a turn is not seen.
- **A part taken off its car** is watched from when its label is read next (a rescan), not at once.
- **"As if it had driven so for long"** is wrong for the first minutes of a real drive: a tyre takes six minutes to warm, an engine ten. How long a car
  has driven before it is seen is not known, and a recording mostly shows cars in the middle of a drive. The start of the drive of a car that was parked is what this gets wrong.
- **The jump from cold to warm shows** in the picture where a parked car starts to drive on camera. `RS_ThermalUse=Car,engine=off,speed=0` and
  `set_thermal_use` do it slowly.
- **Whether a car is electric** its label does not say: it has a warm bonnet. A tag says it.
- **A car that stands has driven or has not.** One that is parked when the recording starts is cold; `parked=<minutes>` says otherwise.
- **A crowd of moving cars** takes a sensor's heat lines, one each: the 256 nearest are drawn warm (ADR-0061).
- **Not here:** people, trucks and buses (no recipe has figures for them), a machine that runs without moving, wetness.

## Considered

- **Warm every labelled car.** A parking lot would glow.
- **Warm it at the rate a real one warms**, from cold. A recording of a minute would show cold cars in traffic.
- **The velocity the engine reports** for the actor. A sequence and a script that moves an actor leave it at 0.
- **Count from the second step on, a quarter of a metre along its way** (built first). A car placed in two calls, one put somewhere else in every picture and one that trembles were warm as driven for long.
- **Ask for a longer drive before it counts.** A car would drive cold through more of the first pictures of a short recording. Six even moves in place of five let through none of two million random places on a line, where five
  let through seven, for one more cold picture.
- **A label for each recipe in the ini.** The recipe already says what it is for, and a project's own recipe would need two places.
