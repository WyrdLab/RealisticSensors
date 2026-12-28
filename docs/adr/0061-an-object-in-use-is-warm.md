# 0061 — An object in use is warm where it is used

> **Status: Accepted 2026-12-25.** An object that carries the tag or the component is
> drawn warm; a car that carries neither but is labelled as one, and drives, is so by **ADR-0064** (2026-12-26). Amended 2026-12-26: more spots, in groups of 24, and a
> picture as a spot's shape (decisions 1, 7 and 9, and the limits). **Amended by ADR-0062** (2026-12-26): the presets of decision 6 are
> recipes in an asset, and a model says where its parts are. **ADR-0063** (2026-12-26) adds prints, which use the same lines and come after the spots.

## In plain terms

A car on the road looks warm to a thermal camera: the grille and the bonnet, the tyres, the wheels where the brakes sit,
the exhaust. Until now a car of the thermal picture was a parked one that nobody had driven for hours. Now one tag on it,
`RS_ThermalUse=Car`, makes it a car in use. Its warm places follow its engine and its speed, and they take their time: a
tyre warms over minutes, and a bonnet gets warmer for some minutes *after* the car has stopped, because the engine is
still hot and no wind cools it any more.

An object without the tag is drawn as before, to the byte (since ADR-0064: unless it is labelled as a car and drives).

## Decision

1. **Warm places, not a warm object.** A component (`UThermalUseComponent`) holds the state of use (engine on or off, the
   speed, a factor on every rise) and a list of **spots**. A spot is a soft-edged ellipsoid, box or cylinder, or a picture, that warms
   the surface inside it by so many degrees. It rides on the actor, or on a named component, bone or socket of it, so a wheel
   that turns or a bonnet that opens carries its spot; while that part is gone the spot is not drawn. A spot can be told to warm the slots of one library type only.
2. **Where spots overlap, the largest rise counts, never the sum.** Each rise is a measured temperature of a surface over
   the same surface unused, not a heat flow: two measurements of one place do not add up. The hub of a wheel would
   otherwise read the tyre's and the brake's rise together.
3. **Time: two steps, one behind the other.** The engine's warmth `S` goes to 1 (on) or 0 (off) with one time constant
   for each way. The rise of the surface `R` goes to `S · Curve(speed) · RiseScale` with one for each way too. `Curve` runs
   straight between three rises: standing, town (40 km/h), motorway (110 km/h), and is held beyond. A bonnet's standing rise is the
   largest, so the bonnet that warms after the stop comes out by itself. The pair is solved exactly (exponentials), so
   one step of an hour gives what many small ones give, however the frames fall.
4. **It runs on the world's thermal clock**, as every other temperature does. The start is a settled state: an object under a frozen
   clock shows the state it was declared in. Where no speed is declared, it settles at the speed the actor is first seen to move at, whatever
   the thermal clock does, so a car that drives when a recording starts is warm as driven. That takes one step of the world's
   time (a picture taken before the world has moved at all shows it standing), and the step after it is taken the same way: a sequence
   may first put its car on its mark, which looks like a drive. `parked=<minutes>` starts it as it is that long after a town drive.
   A solve or a spin-up of the world leaves the state of use as it is: it is declared, not solved (otherwise a
   spin-up to an hour would undo `parked=5`).
5. **The speed** is the actor's own movement over the world's time, smoothed over about a second. A jump (over 100 m/s in one
   frame) is a teleport and does not count. A stated speed (`speed=`) replaces it.
6. **Presets `Car` and `ElectricCar`** place the spots by themselves: on the wheels the model names (a component, bone or
   socket whose name holds wheel, tire or tyre), else by the proportions of an ordinary car in the box of the actor's
   meshes. One log line says which way each wheel was found. The front is +X unless the tag says otherwise.
7. **To the pixel through the table of ADR-0057.** The index picture's last column (63) names an object's **heat line**, so a
   library holds 62 types at most, one fewer than before. Heat lines are the last 256 lines of the values picture; the lines of
   value sets never move for them. An object in use names one more cell, so it takes a row of its own by the rules
   that were there; the key of every other object is what it was. The shader reads that cell, and only where it names a
   line does it read more. The rise is added to the surface's own temperature before the encoding, so what a camera makes of
   it (emissivity, mirroring) is as for any warm surface. It is not added where a temperature is given: a
   fixed one, or a temperature texture.
   - *Amended 2026-12-26, groups of 24:* a heat line holds 24 spots, and an object has up to ten lines. More than 24 spots are split by
     place, a line for each group, and the first line holds a ball around each group, so a pixel reads only the groups that reach it.
   - *Amended 2026-12-26, the picture shape:* a spot can have the outline of a picture (a hand), thrown flat onto the surface along the spot's Z; only
     what faces it is warmed. The pictures in use are drawn into the tiles of one sheet, `RT_ThermalPictures`, 64 at most.
   - *Amended 2026-12-26, the sheet is read by Load,* with a filter of the shader's own: every scene material carries this code, and a sampler would take
     one of the 16 slots each of them has.
8. **Material mode only.** Stencil mode has one value for each stencil number and no place for a spot. It says so once.
9. **Records.** `thermal_stats.heat_from_use` in the frame metadata names each object in use, by the name `TrackedActors` gives
   it, with its engine, speed and each drawn spot's rise (a picture that has no tile is not drawn, and not named). It is written only in a world that has one, so every other recording keeps its fields.
10. **An actor that comes late is read too.** The tags of an actor spawned while the world plays, or loaded with a streamed level, are read
    before the next picture, once it has begun play (`UThermalWorldSubsystem::ReadLateActorTags`): this one and every other tag that makes a
    thermal component (`RS_ThermalSource=`, `RS_ThermalOccluder=`, ...). Before, only the start of play and `set_actor_tags`
    read them. A component such an actor has already is left as it is.

## The values, and how sure they are

Degrees above the same surface of an unused car. A star is a **placeholder**: nothing was found that measures it.

| Spot | standing | town | motorway | engine's constants (warm / cool) | surface's constants (up / down) |
|---|---|---|---|---|---|
| bonnet, a patch at its rear | 24 | 10 | 6 | 10 min* / 60 min* | 2 min / 2 min |
| bonnet, the rest | 12 | 5 | 3 | 10 min* / 60 min* | 2 min / 2 min |
| grille | 18 | 18 | 18 | 6 min* / 20 min* | 0.5 min* / 0.5 min* |
| tyre | 0 | 12 | 22 | - | 6 min / 20 min |
| wheel centre | 0 | 25 | 15 | - | 6 min* / 20 min |
| exhaust tip | 25 | 30 | 50 | 4 min / 8 min | none |
| underbody and silencer | 25 | 25 | 25 | 4 min / 10 min | none |
| electric car: wheel centre | 0 | 10 | 6 | - | 6 min* / 20 min |
| electric car: bonnet | 2* | 1* | 1* | 10 min* / 60 min* | 2 min / 2 min |

- **Bonnet after the stop, wheels, exhaust tips:** read by eye off the graphs of a study that filmed eight parked cars for
  five minutes (arXiv 1804.10805, figures 3 and 4), three of them plotted, by day at 30 °C. A share of the bonnet's rise there may be the
  sun's.
- **Tyres:** two theses of Chalmers University (odr.chalmers.se, bitstreams 121c94c2 and 88b7fc7d; the inside of the tyre, on a drum) and a
  formula from winter road work (Geosci. Model Dev. 9, 547, 2016, equation 14) agree within a few degrees.
- **Silencer:** SAE 2006-01-1167, figure 11, idling in a hall. **Underbody:** 20 to 44 °C in the same road-weather paper
  (equation 19), at second hand.
- **Inferred, not read:** the bonnet's rises while driving and the 2 minutes its surface lags behind the engine; the grille's rise, the
  standing one too; every rise at motorway speed but the tyre's; the electric car's wheel centre (one source, about its brakes
  alone). The sources give their direction only.
- **By eye:** that the rest of the bonnet rises half as far as the patch at its rear.
- One car differs from the next by half of any of these figures. `rise=` scales them all.

## Consequences and limits

- **Not modelled:** the warm patch on the road under a car and the tracks its tyres leave; hot air; the ribs of a bonnet showing
  through; wind on a parked car; brakes heated by the car's real braking (the wheel centre follows the speed alone); a warm person
  or building.
- **Nothing is warm by itself** but a labelled car that is seen to drive (ADR-0064). Every other object without the tag stays unused.
- **The body does not know the heat.** A spot does not warm the surface beside it, its surroundings or the ground; the energy balance of
  the surface is untouched.
- **A place found by proportions is a guess.** On a car with large wheels or a short tail the tyre's ring then lies beside the tyre. The
  cure is in the model: a component, bone or socket at each hub, named as one (`wheel_front_left`).
- **The bonnet and the exhaust are guesses too, where the model does not name them** (ADR-0062; before it they always were). The
  bonnet's is the front quarter of the car's length: on a model whose windscreen reaches far forward, part of its warmth lies on the
  glass. The exhaust's is at the rear on the left.
- **At most 240 spots an object and 256 heat lines a sensor** (amended 2026-12-26; 24 and 64 before), one line for every 24 spots of an object: the
  objects nearest to the camera are drawn warm, each whole, the others unused, with one Warning. A car that is drawn warm stays so until another is a tenth nearer.
- **A shape's edge can show** where a part of the model does not follow it, such as a grille's box on a smooth bumper.
- **One component per actor** is read, the first, and of several good tags the first.
- **A tag on a component made by hand overrides its settings** when the tags are read: at the start of play, by `set_actor_tags` and by
  a rescan. On an actor that is spawned later the component stands (decision 10).
- **Wheels that are actors of their own** get no heat from the car's tag: a spot warms the meshes of its own actor alone.
- **Cost**, measured with one sensor of 1920 x 1080 and the clock running: eight cars in use add about 0.3 ms to a capture on
  the game thread, most of it their lines in the metadata; on the graphics card no difference was seen. A scene without one
  adds nothing.

## Considered

- **One temperature for the whole car** (`RS_ThermalSource=`, which exists). A car is not warm all over: the roof and the doors stay
  cold, and that is what makes the picture a car's.
- **A painted temperature texture** (`RS_ThermalTex=`, which exists). It needs a picture made for each model, and it does not change
  with the engine or the speed.
- **The nearby-heat-source term** (radiation, falling with the square of the distance). It is what a hot thing does to its neighbours; a bonnet is heated from
  inside, by the air under it, and that term never warms its own actor.
- **Conduction through the bonnet.** The sources measure the outside of the bonnet, not the engine bay: a model of what lies between would
  need more numbers than were found.
- **A larger table instead of the last column.** Both pictures would change size for every scene that uses none of this.
