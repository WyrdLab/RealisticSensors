# The thermal camera's depth-shift allowance

A step-by-step explanation for a user of the plugin. The reference text is in
[README_Thermal](README_Thermal.md), "The true-depth check"; the decision record is ADR-0055.

An interactive version of the pictures below, with sliders, is the file
[README_Thermal_DepthShiftAllowance.html](README_Thermal_DepthShiftAllowance.html): download it and open it in a
browser.

## In short

| | |
|---|---|
| **What it is** | One setting, off by default: the console variable `rs.Thermal.TrueDepth.DepthShiftAllowanceCm`. A distance in centimetres. |
| **When you need it** | Leaves show in the colour picture and are missing from the thermal picture, and their material uses a Pixel Depth Offset. |
| **What it does** | It lets such a surface count as "in the right place" up to that many centimetres behind where it really is. |
| **What it costs** | Within that distance the surface can hide what is behind it: holes fill in, and a nearer object can be covered. |

It concerns the thermal camera in material mode only, with the true-depth check on (`rs.Thermal.TrueDepth 1`, the
default).

## The words

- A **leaf card** is a flat piece of geometry with a picture of leaves on it. Where the picture has no leaf, the
  material cuts the surface away and you see through it. Trees and grass in most scenes are built from many cards.
  A card is an ordinary mesh; "card" only describes its shape.
- A **Pixel Depth Offset** is a feature of Unreal materials. It reports the surface as farther from the camera than
  the geometry is. Foliage materials often use it to soften the lines where cards cross each other.
- The **background value** is what a thermal pixel holds where nothing was drawn.

## What goes wrong, and what the allowance does

Each picture is a side view: the camera on the left looks at a leaf card, with a wall far behind it. Two pixels are
followed, one on a leaf and one in a hole. The two squares on the right show a card with a chequer pattern of leaf
and hole, as the colour camera sees it and as the thermal camera draws it.

### 1. An ordinary leaf card

<img src="./images/thermal_depth_shift_1.png" width="760">

Before the thermal camera draws anything, it measures how far away the visible surface is at every pixel (the
diamond), using the scene's own materials. It then draws each surface and keeps a pixel only if the measurement
falls in a narrow range around that surface. On a leaf it does, so the leaf is drawn. In a hole the measurement
reaches the wall, so the card is dropped there and the wall is drawn. This is how a card keeps its holes.

### 2. A material that pushes its depth

<img src="./images/thermal_depth_shift_2.png" width="760">

This material reports its leaves 20 cm farther away than the card really is (dashed). The measurement lands outside
the kept range, so the leaf is dropped. Nothing else is at the measured distance, so the pixel gets the background
value. The leaves are missing from the thermal picture. *Measured in the test stage.*

### 3. The allowance brings the leaves back

<img src="./images/thermal_depth_shift_3.png" width="760">

The allowance stretches the kept range backwards, for materials that push their depth. With 25 cm, a measurement up
to 25 cm behind the card still counts as the card. The leaves are drawn again, and the holes still show the wall.
*Measured in the test stage.*

### 4. Price one: holes fill in

<img src="./images/thermal_depth_shift_4.png" width="760">

In a hole the measurement reaches whatever is behind the card. Here an object stands 10 cm behind. That is inside
the stretched range, so the card is kept in the hole too and hides the object. Every hole is filled. *Measured in
the test stage.*

### 5. Price two: the card covers a nearer object

<img src="./images/thermal_depth_shift_5.png" width="760">

The material pushes its leaves 20 cm back, and an object stands only 10 cm behind the card. The colour camera shows
the object, in front of the pushed leaves. The thermal camera draws the card over it, because the object lies
inside the stretched range. With the allowance at 0 this view is drawn correctly. *This follows from the rule; it
has not been run in a test stage.*

### 6. A value that fits

<img src="./images/thermal_depth_shift_6.png" width="760">

Keep the allowance as small as the material needs. This material pushes 5 cm and the object is 10 cm behind. An
allowance of 5 cm keeps the leaves and leaves the holes open.

## How to tell that your scene is affected

1. **The picture.** The thermal picture has patches with the background value where the colour picture shows
   leaves. Whole cards go missing, not only their edges.
2. **The engine log.** Each thermal camera reports how many material slots have a depth offset wired up:

   ```
   ThermalSensor[<owner>.<component>]: <n> depth-shifting slot(s): their own material has a Pixel Depth Offset; the check gives them rs.Thermal.TrueDepth.DepthShiftAllowanceCm (ADR-0055)
   ```

   The count includes a material whose offset is wired up but currently 0. A count above 0 means "could be
   affected", not "is affected".
3. **The material.** In the material editor the *Pixel Depth Offset* input of the material has something connected
   to it.

## Choosing a value

- **Large enough:** at least as far as the material pushes its depth. A push larger than the allowance still loses
  the leaves.
- **Small enough:** less than the distance from the card to the nearest thing behind it that must stay visible.
  Anything closer than the allowance can be hidden by the card.
- **When both cannot hold:** in a dense tree crown, leaves sit a few centimetres behind other leaves. If the push is
  larger than that spacing, no value keeps both the leaves and the holes. Pick the error you can live with, or
  remove the cause (the table below).

| Your choice | What you get | What you give up |
|---|---|---|
| Leave the allowance at 0 (default) | Everything else in the picture is exact. | Surfaces whose material pushes its depth are missing from thermal. |
| Set an allowance | Those surfaces are drawn. | Within that distance behind them, holes can fill and nearer objects can be covered. |
| Disconnect the Pixel Depth Offset in the material | The cause is gone. No allowance is needed. | The colour picture loses whatever the offset was there for. |
| Switch the whole check off, `rs.Thermal.TrueDepth 0` | No surface is ever dropped. | Every leaf card is drawn as a solid rectangle, in the whole scene. |

## Common questions

- **Is a whole card dropped, or only parts of it?** The check decides pixel by pixel, never per card. A whole card
  goes missing only because every leaf pixel of that material is pushed by the same amount. The allowance is per
  pixel too: a hole fills only at pixels where something stands closer behind than the allowance.
- **Do the size or the orientation of the card matter?** Not by the rule, which compares distances pixel by pixel.
  The test stage passes with a camera facing the cards and with one looking at them from an angle of about 30
  degrees.
- **Does it concern only leaf cards?** No. It follows the material, not the shape: any surface whose material
  pushes its depth is affected. The test stage has such a material on tree meshes only; for a solid mesh this
  follows from the rule and has not been run.
- **Does it concern Nanite meshes?** Yes, the same way. In the test stage a Nanite tree and an ordinary tree with
  such a material both lost every leaf pixel at allowance 0 and both kept every leaf pixel at 25 cm.
- **Is this the wind problem?** No. Leaves lost because the wind moved them are a separate matter with its own
  remedies ([README_Thermal](README_Thermal.md), "Leaves in the wind"). A material that pushes its depth loses its
  leaves standing still.

## What was measured

In the test stage (`S15_TrueDepth`, in the plugin's testbed), in three thermal cameras: one facing the cards, one
looking at them from an angle, and one orthographic. The tree material there can be set to push its depth by a chosen amount.

| Material pushes | Behind the card | Allowance | Result |
|---|---|---|---|
| 1, 5 or 20 cm | wall, far | 0 | Every leaf pixel lost. |
| 1, 5 or 20 cm | wall, far | 25 cm | Every leaf pixel kept. The holes show the wall. |
| 50 cm | wall, far | 25 cm | Every leaf pixel lost: the push is larger than the allowance. |
| 5 cm | flat object, 10 cm | 0 or 5 cm | Every hole shows the object. Right. |
| 5 cm | flat object, 10 cm | 25 or 100 cm | Every hole shows the card. Wrong: the holes are filled. |

The stage asserts the first two rows and measures the others without a threshold.

## Details

- The check keeps a pixel when the measured distance is within the **tolerance** of the surface: 0.5 cm, or 0.05 %
  of the distance if that is larger (5 mm at 10 m). The allowance is added to the tolerance on the far side only.
  On the near side nothing changes.
- Only materials that use a Pixel Depth Offset get the allowance. Every other surface keeps the plain tolerance,
  whatever the allowance is.
- A material whose offset is wired up but 0 also gets it. With an allowance above 0 its holes can fill too.
- Only the material's own offset is seen. A surface moved by wind or by displacement gets no allowance.
- It is one value for the whole world, read at every capture. A negative value reads as 0.
- The value in force is written to the engine log, not to a recording's `sensor_config.json`. Note it yourself if a
  recording depends on it.
- See-through materials, such as glass, are never checked, with or without an allowance.
- The pictures are a model of the rule, drawn to scale along the viewing direction only.
