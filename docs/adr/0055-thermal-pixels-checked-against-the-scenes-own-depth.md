# 0055 — Thermal material mode: each pixel is checked against a distance picture taken with the scene's own materials

> **Status: Replaced by ADR-0057 on 2026-12-21. Accepted 2026-12-08 — the owner's decisions in the testbed's design for the thermal camera's drawing,
> part 1 ("the thermal camera takes the shape of things from the scene itself"), accepted on 2026-12-08 with two of
> them restated, and the last two settled after the measuring, on 2026-12-09 (UTC).** The wording below is the
> building session's; where a choice was the building session's and not the owner's it says so. Built on branch
> `work/thermal-true-depth` in four steps: the check, the test scene, moving meshes held still, and an allowance for
materials that shift their own depth (decision 13).

## In plain terms

In material mode the thermal camera gives every mesh one thermal material for its picture and puts the mesh's own
material back after it. That one material knows nothing of the mesh's own material, so the thermal picture lost what
the own material gives the mesh: a leaf card was drawn as a whole rectangle, holes and all, and only one side of a
surface was drawn, so a tree crown seen from behind was missing. The label camera and the colour camera had neither
error, so thermal disagreed with them.

Now each thermal camera first takes a picture of distances from its own view while every mesh still wears its own
material. That picture knows where the scene really has a surface: a card's holes are holes in it. Then the thermal
picture is drawn as before, from both sides of every surface, and a thermal pixel is kept only where its distance
matches the distance picture. Where it does not, what is really behind shows, or sky.

Words used here. **Material mode** is the thermal sensor's `Config.SourceMode = Material` (README_Thermal, "Material
Mode"). The **pass material** is `M_ThermalPass`, the one thermal material; a **pass instance** is a copy of it with its
own values. The **swap** gives every mesh a pass instance for the thermal render and puts its own materials back after
it. The **distance picture** is the new render of this record. The **check** is the comparison of a thermal pixel's
distance with it. **Vertex movement** is a material's World Position Offset, the way a material moves a mesh's
vertices while it draws: wind on leaves and grass. A **scene proxy** is the engine's render-side copy of a mesh
component; **Nanite** is the engine's virtualized geometry.

## Context

1. A leaf card's holes come from its own material's opacity mask. The pass material has no mask, so the whole card
   was drawn, and in a tree the cards hid one another and what was behind them.
2. A back face is drawn only when the material is two-sided. The pass material was one-sided, so the back of every
   surface was missing, the back of a two-sided leaf too.
3. A see-through surface (glass, water) is drawn by its own material without writing distance. The thermal picture
   draws it as a surface, which is right for long-wave infrared, where glass and water are opaque.
4. The leaves of a scene move with the wind through their own material; the pass material does not move them. So the
   thermal camera has always drawn every mesh at its rest pose while the other sensors drew it moving.

A throw-away prototype on one licensed outdoor scene (not in any repository) showed the idea working and the leaves
lost to wind; its numbers are not reproduced by any test here and are not given.

## Decision

Decisions 1 to 6 are the owner's (2026-12-08; how leaves are held still and the default were settled on 2026-12-09); under each, how it is built.
Decisions 7 to 13 are the building session's (13's default is the owner's to set).

1. **Part 1 only** (the owner's): leaf cards, both sides, see-through surfaces. Getting off the material swap and
   drawing things that are not meshes are part 2, with a design of its own.

2. **The distance picture and the check.** Before the swap, each material-mode thermal sensor renders the scene's
   depth from its own view into a picture of its own (`TrueDepthRT`: 32-bit float, the sensor's size, made with the
   sensor, no shared asset), with the same pose, field of view, hidden list and show-only list as the thermal picture,
   as a camera cut, with every mesh in its own material. It is a depth-only render: lighting, shadows, fog,
   translucency, particles, decals and post-processing are off for it (`UThermalSensor::RenderTrueDepthPicture`).
   The pass material is now opaque and two-sided. A pixel whose depth differs from the distance picture by more than
   `max(AbsTol, RelTol × its depth)` is pushed far away (Pixel Depth Offset) and writes the background value, so what
   is really behind it shows; with nothing behind it reads as sky. So a card keeps its holes, the back of a two-sided
   surface is drawn, and the back of a one-sided surface is not (it is not in the distance picture either). The
   pixel's own depth is its device depth converted the way the scene-depth capture converts the distance picture, in
   both projections (`M_ThermalPass`, node `TrueDepthFail`). Under `UntaggedFallback = Hide` the distance picture shows
   exactly what the thermal pass draws (the walk's show-only list), or a drawn mesh behind a hidden one would fail.

3. **See-through slots skip the check** (part of the design the owner accepted; the keying is the building session's). A slot whose own
   material is neither opaque nor masked is not in the distance picture, so its pixels would always fail: it draws
   through an unchecked twin of its pass instance (`bTrueDepthCheck` 0). The twin is keyed on its checked instance,
   so a checked and an unchecked slot never share one; every write to a pass instance goes through `SetPassScalar` /
   `SetPassTexture`, which write the twin too (a NOTE at the helpers says why a direct write would leave the twin
   stale). A twin no walk used is dropped; all go at shutdown.

4. **The check is on by default** (the owner's, on the condition that the test scene passes with a tree material of
   the kind that went wrong in the label work: cut-out, two-sided, wind-moved, shifting its own depth; and that a wrong
   depth read on an orthographic camera is fixed first: decision 2, the pixel's own depth). What the stage shows of
   that condition: such a tree keeps its leaves in wind when it is Nanite (5A) or with the setting (5B); a depth
   shift of more than the tolerance loses the leaf pixels on any mesh at the default allowance, 0, and keeps them
   with an allowance that covers the shift (decision 13). What the default allowance should be is open with the owner.
   Console variables, read at every capture:

   | Console variable | Default | What it does |
   |---|---|---|
   | `rs.Thermal.TrueDepth` | 1 | 0: no distance picture and no check; the pass stays two-sided |
   | `rs.Thermal.TrueDepth.AbsTolCm` | 0.5 | the absolute tolerance, cm |
   | `rs.Thermal.TrueDepth.RelTol` | 0.0005 | the relative tolerance, times the pixel's depth |
   | `rs.Thermal.TrueDepth.HoldMovingMeshes` | 1 | 0: moving meshes are not held still for the distance picture (decision 5) |
   | `rs.Thermal.TrueDepth.DepthShiftAllowanceCm` | 0 | the depth-shift allowance, cm (decision 13); 0, a negative value or not-a-number: none |

   The engine log says once per sensor, and again at every change, whether the check is on and with which tolerances
   (`ThermalSensor[<owner>.<component>]: true-depth check on (abs 0.5 cm, rel 0.000500000024, depth-shift allowance 0
   cm) (ADR-0055)`, or `off`), and a
   Warning when it is asked for and cannot act: no distance picture, or no `TrueDepth_Params` in `MPC_ThermalScene`
   to carry the switch and the tolerances to the material.

5. **Moving meshes held still, two ways** (the owner's: "both").
   - **(A) Automatic, with the check, for the distance picture only.** Just before the distance picture every moving
     Nanite and skeletal mesh gets a World Position Offset disable distance of 1 cm on its scene proxy (the proxy's
     public `SetWorldPositionOffsetDisableDistance_GameThread`), so it draws at rest there; right after that render
     each gets its own component's value back, on every path out (`Thermal/ThermalMotionHold.h`). No other sensor's
     render sees it. A mesh is moving when it is registered, visible, its vertex-movement switch is on and one of its
     materials moves vertices. Its cost is the timing stage `true_depth_hold` (`rs.Thermal.StageTiming`); a held
     Nanite mesh at the default disable distance has its draw commands cached again twice per held render (a NOTE in
     the header). The log says once, and again when the counts change: `moving meshes held still for the distance
     picture: <n> Nanite, <n> skeletal; <n> moving meshes NOT held (...)`.
     What it cannot do: other proxies have no such setter (the base one is empty), so a moving mesh that is neither
     Nanite nor skeletal keeps moving in the distance picture, and the check drops what moved of it; a material set to
     always evaluate its offset ignores the disable distance and is counted as not held; the landscape is left alone.
   - **(B) A sensor setting, `Config.bDisableWorldPositionOffset`, off by default.** On when a thermal sensor is
     initialized, it holds vertex movement off on every static and skinned mesh component of the world, in every
     sensor's picture and the main view, through each component's own switch, from that initialization to the
     sensor's shutdown (`UVertexMotionHoldSubsystem`). Meshes made later (landscape grass made near a moving camera, a
     mesh spawned mid-recording) are turned off before every render, by the end-of-frame updates the engine sends
     before every scene capture and at the end of every frame. When the last such sensor shuts down, each component
     the hold turned off and that is still off gets its movement back; one that was off before is not touched. With it,
     thermal and every other sensor see the same leaves, at rest. What it costs: no sensor shows any vertex movement;
     the sweep walks every actor of the world before every render while held (not measured). What it cannot do: a mesh
     component that is not a static or skinned mesh, and a material that always evaluates its offset, keep moving.
     Decision 8 says when it acts.

6. **Thermal reference recordings are re-recorded once**, in a commit of their own, after the owner has seen the
   before and after (the owner's). On this build no picture of the one reference that holds thermal files,
   `s12_radiometry`, changes; its thermal `sensor_config.json` gains the key of decision 8, so that one file's entry
   in the reference is what there is to re-record.

7. **The material-type picture** (`debug_material_type`, ADR-0023) is drawn by the same swap, so it gets the same
   check and the same twins.

8. **The setting holds for the whole recording** (the owner's words; the building session's build). It acts as it
   stands when the thermal sensor is initialized and stays so until the sensor shuts down. A change on a started
   sensor (`configure_sensor`, Blueprint) has no effect until the next initialization, and logs a Warning once per
   change that says so. Every `sensor_config.json` the sensor writes states the value in force,
   `thermal_config.world_position_offset_disabled`. That is the sensor's OWN setting: while one thermal sensor holds
   the world, another thermal sensor's file still says false, and no other sensor's file records the hold (a record
   for the whole recording is not built). A session
   change initializes a sensor again only when a session-fixed field (its size) was set between the sessions. The
   world hold exists in game and play-in-editor worlds only: in an editor world the switch it turns off is a saved
   property of a placed component, and a level saved while held would write it into the map.

9. **The thermal capture and its material-type render switch off lighting they never use**: global illumination,
   Lumen, reflections, ambient occlusion, sky lighting, contact, capsule and distance-field shadows, light functions
   and MegaLights. The pass material is unlit. With these on, the two-sided pass material changed the COLOUR camera's
   picture of the same world in the prototype, by much more than two runs of one build differ; with them off, by no
   more than before this work. The thermal picture was the same on every pixel either way. Which feature matters was
   not separated; a lighting cache the renders share is a guess.

10. **The sun's shadow map is drawn with the check off.** When the sensor renders the depth picture from the sun
    (ADR-0014), every swapped mesh already wears its pass instance, and the distance picture is this camera's: with
    the check on, the sun's view would compare its pixels with the camera's distances at the same screen position
    and push them away, and swapped meshes would cast no shadow. The switch is off for that render and on again after
    it, on every path.

11. **Each thermal sensor has its own distance picture**, sized like it; two sensors in one world never share one. A
    pass instance kept across a re-initialization (auto-labelling off) reads the current picture: the re-init makes
    the picture with the same outer and name, so the object is reused at its new size (a comment at the write says
    what would break this).

12. **The first frame's shaders before the distance picture** (ADR-0053): at a recording's first capture the shader
    rounds also run before the distance picture, with every mesh still in its own material, so a cut-out material not
    yet built does not draw solid there. And before the automatic hold (5A) reads the meshes, the sensor sends the
    world's end-of-frame updates: right after another thermal sensor's capture the scene proxies still hold that
    sensor's pass materials (its restore only marks them to be updated), and the hold read every mesh as still, held
    nothing and lost the moved leaves (seen on a GPU, two thermal cameras captured one right after the other). The
    scene capture sends the same updates again before it renders; the extra call is one more broadcast per thermal
    capture, booked in the `true_depth` timing stage (outside the hold's span, so `true_depth_hold` times the hold
    alone), and while the setting holds it runs the world sweep once more (not measured).

13. **An allowance for a material that shifts its own depth** (the building session's; off by default, and what the
    default should be is the owner's). A material with a Pixel Depth Offset draws its surface farther from the camera
    than the surface is: the distance picture holds the shifted depth, the pass material draws the unshifted one, and
    the check dropped every such pixel shifted by more than the tolerance (a leaf card of such a material was missing
    from thermal).
    - **Which slots.** A slot is depth-shifting when its own material has a Pixel Depth Offset connected:
      `IsPropertyConnected(MP_PixelDepthOffset)` on the material's cached expression data, the same graph analysis
      the engine's own `UMaterial::HasPixelDepthOffsetConnected` reads (for an instance, its parent's unless it
      overrides layers). It reads the graph, not the value: an offset connected but 0 (a parameter at 0, a node that
      adds nothing) counts, and an offset a static switch leaves out of the compiled shader may count too. Vertex
      movement and displacement are not counted. A slot that counts and does not shift is harmless at allowance 0,
      and above 0 pays the price below for nothing.
    - **The rule.** For a depth-shifting slot a pixel passes while the distance picture is farther than the pixel by no
      more than the tolerance plus the allowance, and nearer by no more than the tolerance; every other slot keeps the
      two-sided tolerance. At allowance 0 the rule is the old one (`M_ThermalPass`, node `TrueDepthFail`, input
      `Shift`). The far bound is the tolerance PLUS the allowance, not the larger of the two: either is the old rule at
      0, and a sum keeps the tolerance's meaning at every allowance.
    - **How it reaches the material.** The same way as decision 3: a depth-shifting slot draws through a twin of its
      pass instance with `bTrueDepthShift` 1, keyed on its checked instance; `SetPassScalar` / `SetPassTexture` write
      it too; a checked, an unchecked and a depth-shifting slot never share an instance (a see-through slot stays
      unchecked whatever its offset). The allowance is one value for the world, `TrueDepth_Params.w` in
      `MPC_ThermalScene` beside the tolerances, read at every capture and named in the check's log line.
    - **The log** says once per sensor, and at every change, how many slots the swap found depth-shifting, the world
      over: `ThermalSensor[<owner>.<component>]: <n> depth-shifting slot(s): their own material has a Pixel Depth
      Offset; the check gives them rs.Thermal.TrueDepth.DepthShiftAllowanceCm (ADR-0055)`.
    - **What it costs.** A depth-shifting slot's hole (a card's cut-out) has no card in the distance picture, so there
      the picture holds what is behind the card. When that lies behind the card by less than the tolerance plus the
      allowance, the card's own pixel passes, is nearer, and hides it: the hole shows the card. What lies farther
      behind still shows through. In the test scene, a plane 10 cm behind a card: every hole pixel showed the plane at
      allowance 0 and 5 cm and the card at 25 and 100 cm, in all three thermal cameras. The same rule reaches the
      card's SOLID pixels: where the scene shows something between the card's real place and its shifted depth (a
      card shifted 20 cm, an object 10 cm behind it), the other cameras show that object and, with an allowance
      that covers the gap, thermal draws the card over it. That follows from the rule; no stage has such a case,
      so it has not been seen on the engine.

## What a user meets

- Thermal pictures of any scene with leaf cards, grass or thin two-sided parts change: holes show what is behind,
  backs of two-sided surfaces are drawn. No picture of the thermal reference recording changed (decision 6).
- One more render per material-mode thermal frame, the distance picture. Its time is the timing stage `true_depth`.
- A material that shifts its own depth by more than the tolerance loses its pixels unless
  `rs.Thermal.TrueDepth.DepthShiftAllowanceCm` covers the shift (decision 13; off by default).
- With wind and no setting: a Nanite or skeletal tree keeps its leaves in thermal, drawn at rest while the other
  sensors draw them swaying; a tree that is neither loses the leaf pixels the wind moved more than the tolerance, and
  grass is patchy. With `Config.bDisableWorldPositionOffset`: nothing sways in any sensor, and thermal keeps every leaf.
- A recording's `sensor_config.json` carries `thermal_config.world_position_offset_disabled`, written always.

## Evidence

- Unit tests (no GPU): `RealisticSensors.Thermal.TrueDepth.*` (the distance picture before the swap, one per sensor,
  the Hide mode's lists, the switch off, the twins, the sun's shadow map, kept instances after a re-init, the log
  line, the depth-shift twins, their count in the log and the allowance in the collection),
  `RealisticSensors.Thermal.MotionHold.*` (the hold's counts and restore, its log line),
  `RealisticSensors.VertexMotionHold.*` (two holders, meshes made later, the sensor setting held for the whole
  recording, a holder after a dead one, game worlds only), `RealisticSensors.Thermal.FirstFrameShaders.
  OwnMaterialsBeforeTheDistancePicture`.
- The testbed's stage `S15_TrueDepth`, on a GPU, in both modes, with three thermal cameras (two perspective, one
  orthographic) and the check on and off: a card's holes show the wall behind it; a translucent pane is drawn; the
  back of a two-sided plane is drawn and of a one-sided one not; a sphere is drawn; a cut-out, two-sided tree material
  on a Nanite and a non-Nanite mesh keeps every leaf pixel when still; with negative tolerances no checked pixel is
  drawn, the pane still is; a camera initialized again at another size keeps the check; with wind, the Nanite tree
  keeps every leaf pixel in every thermal camera, two cameras captured back to back included, and with the setting in
  force both trees do and every label camera sees the tree at rest; the setting switched on a started camera changes
  nothing until its next initialization, and each session's file states the value in force; with an allowance of 25
  cm a tree whose material shifts its depth by 1, 5 or 20 cm keeps every leaf pixel on both meshes in every thermal
  camera and its holes show the wall, at 0 it loses every leaf pixel, and every other pixel is the same at 25 as at
  0 (in that scene no slot without an offset has anything within 25 cm behind it, so this does not show that the
  allowance stays off such slots; that rests on the code: only a depth-shifting slot's twin carries `bTrueDepthShift` 1). What the stage measures without asserting is in its docstring: the allowance's price above, and a 50 cm shift at
  25 cm, which loses every leaf pixel.
- At allowance 0 the thermal, label and material-type pictures of the test scene, in six states (check off, on twice,
  negative tolerances, a tree shifting by 1 and by 20 cm), were byte-identical before and after decision 13: one
  comparison made while building, kept by no test.

## What it does not do, and known limits

- **A mesh that cannot be held loses its moved parts** (decision 5A): without the setting, a moving mesh that is
  neither Nanite nor skeletal, or whose material always moves, loses every pixel the wind moved further than the
  tolerance.
- **A material that shifts its own depth** (a Pixel Depth Offset in the scene's own material) by more than the
  tolerance plus the allowance loses those pixels, and at the default allowance, 0, that is every shift above the
  tolerance (decision 13). A lost pixel reads as background, not as what is behind it: the distance picture holds
  the card there, so what is behind fails its own check too. An allowance above 0 makes a depth-shifting card hide
  what stands close behind its holes, and what the scene shows in front of its shifted depth.
  Only the slot's own material's offset is seen (decision 13, "Which slots").
- **The landscape** keeps its own thermal material (`M_ThermalLandscape`) and is not checked.
- **Things that are not meshes** (particles, splats) still have no thermal value.
- **Thermal draws a mesh at its rest pose.** With wind on and no setting, a leaf in thermal can sit away from the same
  leaf in the label and colour pictures; this was so before this work.
- **The sun's shadow map is drawn with the pass material**, so a leaf card casts a solid shadow there (as before this
  work).
- **Not run on a GPU or in a unit test:** skeletal meshes, instanced meshes, a material that always moves and the
  landscape, under either hold; dense Nanite geometry against the new depth read; the setting's sweep cost on a large
  scene.

- **Addendum, 2026-12-13: the material swap itself takes Lumen's bounce light from a colour camera in the same
  world.** Decision 9 called a shared lighting cache "a guess". It was measured since: every `SetMaterial` of the
  swap and of the restore re-creates the mesh's render state (`UMeshComponent::SetMaterial` marks it dirty), the
  primitive is removed from and added back to the scene, and Lumen frees its cards. On a small test scene the
  colour picture's mean fell by 5 to 7 levels of 255 for as long as a material-mode thermal sensor captured, and
  not at all with Lumen's diffuse indirect lighting off or with the swap skipped. Not seen on a large outdoor
  scene; why is not known. Switching the thermal capture's own lighting off (decision 9) does not prevent it. No
  golden can show it: both sides of a comparison record with thermal on. The remedy is to stop swapping, which is
  the subject of the next decision record on how the thermal camera draws; this record's checks stay as they are
  until then.

## What was tried and did not work

- **An opacity mask on the pass material** (the clean way: mask out a pixel whose distance does not match) had no
  effect at all, not even a constant 0, with `r.EarlyZPassOnlyMaterialMasking 0` and with Nanite off from start-up.
  Cause not found; untested suspects are Substrate and Nanite's cached raster state. The depth push (decision 2)
  works in its place; if it shows a defect, this question comes back. A `NOTE:` at `RenderTrueDepthPicture` says so.
- **Switching vertex movement off and on around the distance picture through each component's switch** cost far
  more than a frame can afford on a large scene (the prototype's measurement, not reproduced by a test here): the component's setter marks its render transform dirty, and a component
  that is not Movable then makes its scene proxy again. The proxy's own movement flag has no exported setter, so the
  automatic hold uses the disable distance (5A), which only Nanite and skeletal proxies honour.
- **The Pixel Depth material node** disagreed with the captured depth under an orthographic projection (seen: two
  boulders dropped by a top-down camera on one stage while flat faces matched; in the true-depth stage the old read
  failed the Nanite tree in the orthographic camera and passed the sphere). The pass material now reads the pixel's device
  depth and converts it the way the distance picture was converted (decision 2).

## What would make it wrong

- A surface the scene draws that a thermal picture drops with the check on and draws with it off, other than the
  limits above: the distance picture and the thermal pass disagree on what they show (a hidden or show-only list, a
  primitive kind one of them skips), or on the pixel's depth.
- Another sensor's picture that changes when a thermal camera with the check is added, beyond what two runs differ by:
  the hold or a render setting reached it.
- A thermal sensor whose own `world_position_offset_disabled` does not match the setting it was initialized with.
