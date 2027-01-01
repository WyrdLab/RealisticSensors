# Thermal Camera Sensor

## Overview

Camera sensor that outputs synthetic LWIR (8–14μm) thermal infrared imagery. Maps semantic class stencil values to physically-motivated apparent temperatures using Stefan-Boltzmann radiance calculations with per-class emissivity, solar loading, and environment reflection.

In its default stencil mode it reuses the same stencil pipeline as the Semantic Segmentation sensor — if segmentation is already configured, the thermal sensor works with zero additional scene preparation. Material mode draws per-pixel thermal values through the scene's own materials, once a project has been prepared with the scene tool ("Material Mode" below).

## Post Data Analysis
**As a first step to analyzing the sensor data, use the specific sensor python workflow → See the RealisticSensorsForge repo (rsforge CLI)**

## Thermal Model

Per-pixel apparent temperature computation:

```
Surface temperature (stencil mode, a class that is not fixed; material mode: see "Material Mode"):
    T_surface = T_air + α_s × SolarSurfaceGain × sin(sun elevation)^k

Apparent temperature (what the LWIR camera sees):
    T_env⁴ = F_sky × T_sky⁴ + (1 - F_sky) × T_ground⁴    (T_sky: the 8–14 µm sky at the tilt read from F_sky;
                                                       T_ground: the landscape's level, else the air)
    L_sensor = ε × σ × T_surface⁴ + (1-ε) × σ × T_env⁴
    T_apparent = (L_sensor / σ)^0.25                      (raw/: the clean channel, no detector stage)

Measured copy (debug_measured_temp only):
    T_measured = DetectorStack(T_apparent)                (MTF → FPN gain/offset → NETD → dead pixels)
```

That is a matt surface. In material mode a smooth one mirrors: its ε falls toward a flat view and `T_env` is what lies in
the mirrored direction ("Smooth surfaces that mirror" below). A car in use is warm at its engine,
tyres, wheels and exhaust when it is labelled as a car and drives, or when its actor carries one tag ("An object in use: heat from use" below).

Fixed-temperature surfaces (e.g., skin at 37°C, sky at -40°C) bypass the surface temperature calculation entirely.

### Physical Effects Modeled

| Effect | Implementation |
|--------|---------------|
| **Emissivity** | Per-class ε (0–1). Metals ~0.05, painted surfaces ~0.9, skin ~0.98 |
| **Solar loading** | `α_s ×` the environment's solar gain heats non-fixed surfaces: by the sun's elevation in stencil mode, by each pixel's facing in material mode |
| **Environment reflection** | Low-ε surfaces reflect LWIR from surroundings (sky + ambient blend) |
| **Sky view factor** | Controls cold-sky vs warm-surroundings ratio in reflected radiance |
| **Sensor noise** | Gaussian NETD (Noise Equivalent Temperature Difference) and the other detector stages, on the measured copy only (see "Clean and measured channels") |
| **Material presets** | 25 physics-based presets (Skin, Asphalt, Concrete, AluminumPolished, etc.) |

## Pipeline

```
InitializeSensor
    ├─ Join the world's label readers     (stencil mode: the world labels every mesh from its tags, ADR-0051)
    ├─ BuildThermalLUT()                  (the world's data asset → values by class)
    ├─ ApplyStencilMaterial()             (PP material for stencil readback)
    └─ Rescan()                           (RS_Thermal= overrides, held by actor; the world hands out private numbers)

Per Capture
    └─ PrepareCapture()                   (the capture's view keeps the stencil table in force)

Per Frame (one frame the readback rendezvous decided, ADR-0035)
    ├─ GatherFrame()                      (game thread: the landed pictures and the settings of the frame's capture)
    ├─ ComputeFrame()                     (frame worker, ADR-0049)
    │      ├─ DecodeFrame()               (each pixel → surface temperature, emissivity, sky view: from the class table in
    │      │                               stencil mode, from the picture in material mode)
    │      ├─ ComputeTemperatureField()   (→ apparent temperature, then the detector stages)
    │      ├─ DetectTemperatureRange()    (min/max stats)
    │      └─ the images                  (EXR, PNG, colorized)
    └─ delivery at the next capture       (game thread: files, live view, metadata; a synchronous capture: before it returns)
```

`rs.Thermal.StageTiming 1` logs one line per capture with each stage's time. The stages of `ComputeFrame` are printed
after `off_game_thread=`: they are those of the frames delivered in that capture, and are not part of its `total`.

## Setup

1. **Label actors** with tags: `RS_Seg=Car` or `RS_Seg=14` on the actor or a mesh (the world labels from them, as for
   segmentation; a stencil typed onto a mesh by hand is not a label, README_Segmentation "Labels are the world's")
2. **Stencil material**: auto-loads from `/RealisticSensors/Materials/MI_SemanticStencil`
3. **Data asset**: the world's (`LabelPalette` on the world's recorder, CARLA by default). `Config.PaletteAsset`
   empty means the world's; another asset refuses the sensor's start. A world path that is not empty and does not
   load refuses it too, in either mode (README_Segmentation, "Labels are the world's"). A host that packages must put
   its class list in its cook (a directory it always cooks, or a hard reference from cooked content). The plugin's
   default list (`DA_SEG_CARLA`) is in every package without that (the sensor classes load it when the plugin starts);
   its other lists under `SensorPresets` are in a package only if the host always cooks that folder or references them
4. **Thermal overrides** (optional): add `RS_Thermal=` tags for per-actor temperature control

Note:
  - Requires **Project Settings** → Rendering → Custom Depth-Stencil Pass = `Enabled with Stencil`
    - Should be automatically be set by plugin on startup.
  - Limitation: Translucent/transparent materials (glass, water, particles) do not write to Custom Depth and will be labeled as whatever is behind them. Make transparent objects opaque for ground truth capture if their labels are needed.
  
## Per-Actor Thermal Overrides (RS_Thermal Tags)

Each mesh of an overridden actor gets a private stencil number from the world (ADR-0051), so overrides are per-actor,
not per-class; the override itself is held by actor. Each frame resolves a pixel's stencil through a table built
from the data asset's class values, the world's tables (the class and the actor each number stands for) and the
overrides: a number of an overridden actor (its private numbers) reads the override, and a value the tag leaves out (temperature and whether it is fixed, emissivity, absorptivity) is the class's
that number stands for; on an unlabelled mesh's private number it is the data asset's entry at that number. A
rescan (`rescan_world`, `rescan_sensor`) reads every override again from the tags, and a private number is held only
while an override is held: an actor whose tag was removed, or edited to a value with nothing stencil mode can draw (`RS_Thermal=`),
without telling RS loses its override and its private numbers with it. A mesh another stencil-mode thermal sensor
still holds keeps its number until that sensor is rescanned too (`rescan_world` rescans both).
The table is built again only when a label or an override changes, and each capture keeps the one it drew with, so
a change between a capture and its export reaches later frames only. The world puts each mesh's own stencil back
when the last sensor that reads labels leaves. Use sparingly, consider adding additional semantic classes if needed
often.

| Tag | Effect |
|-----|--------|
| `RS_Thermal=Concrete` | Apply material preset (case-insensitive) |
| `RS_Thermal=45.0` | Fixed temperature at 45°C |
| `RS_Thermal=45.0,0.3` | Fixed 45°C + emissivity 0.3 |
| `RS_Thermal=45.0,0.3,0.8` | Fixed 45°C + emissivity 0.3 + solar absorptivity 0.8 |
| `RS_ThermalUse=Car,speed=40` | A car in use: its bonnet, grille, tyres, wheels and exhaust are warm (material mode; "An object in use" below). Works beside an `RS_Thermal=` tag |
| `RS_Thermal=eps=0.9,skyview=1.0` | Named keys (any order, after any positional values): `temp`/`fixed`, `eps`, `alpha`, `tau` (`fast`\|`medium`\|`slow`), `offset`, `curv`, `noisescale`, `noiseamp`, `rho`, `cp`, `k`, `thickness` (mm), `skyview`. `rho`, `cp`, `k` and `thickness` say how a print fades ("Prints" below) |

`eps` and `alpha` are clamped to 0..1, named or bare, in both source modes: a negative one is 0. `RS_Thermal=45,-1,0.8`
is therefore emissivity 0, not "the class's", which is what stencil mode took a negative bare value for until
2026-12-12. To keep the class's value, leave the key out: `RS_Thermal=temp=45,alpha=0.8`.

Both source modes read this one grammar. Stencil mode draws three of its values, `temp`, `eps` and `alpha`: it has one
value per stencil number, with no surface normal and no thermal level of the actor's own for the rest. A tag that
gives any other key (`offset=15`, `curv=0`) has its drawable values applied and the others named in the log, once per
actor and tag value: a Warning, or a Log line where each is an `offset`, `curv` or `noiseamp` of 0. A tag that gives
none of the three leaves the actor as if it had no such tag, with a Warning.

`skyview` is the sky-view factor of the actor's own thermal level (`FMaterialThermal::SkyViewFactor`): the
fraction of its long-wave exchange that goes to the sky rather than to air-temperature surroundings, 0..1
(values outside are clamped; a value that is not a number is rejected, like every numeric value of the tag). Without the key a tagged actor keeps its base's value — 0.5 unless a preset or
palette says otherwise; `skyview=1.0` is open flat ground or a roof.

**Two sky-view keys, two properties — they are not the same and do not stand in for each other:**

| | `skyview=` | `svf=` |
|---|---|---|
| Written in | `RS_Thermal=…` | `RS_ThermalDynamic=…` / `RS_ThermalPhysics=…` / `RS_ThermalSource=…` (the tags that create a thermal component) |
| Sets | `FMaterialThermal::SkyViewFactor` of the actor's own thermal level | `UThermalObjectComponent::SkyViewFactorOverride` of the component |
| Meaning | the level's sky-view factor itself | a cap: the component's balance uses `min(environment SkyOpenness, svf)` |
| Default | 0.5 (1.0 for the landscape; a preset or palette may say otherwise) | 1.0 (no cap: the environment's value) |
| Applies | only where the actor owns its own level: tagged, no thermal component, no loaded `RS_ThermalTex=` texture, temperature not fixed | wherever it is written — the tag that carries it creates the component |
| Elsewhere | no effect; the sensor warns once per actor and tag value and names `svf=` | — |

On an actor that carries both a component tag and `RS_Thermal=`, the component owns the temperature, so the
sky-view factor is the component's: write `svf=`.

A tag is `RS_Thermal=<value>` or `RS_Thermal:<value>` — the separator after the tag NAME may be either. Inside
the value a key takes `=` only: `RS_Thermal:skyview=1.0`, never `RS_Thermal:skyview:1.0`. Every numeric value —
a bare token standing where a number goes, or the value of a named key — must contain a number (`45`, `-5.5`,
`.5`, `1e-3`, `45C` all do; `abc`, `-`, an empty value, `nan`, `inf` do not). One that does not (a key written
with `:`, a mistyped preset name, `temp=abc`) applies nothing from its token or key and is an Error naming the
tag value, the actor and the token, once per actor and tag value; it used to be read as 0, which for `temp`
pinned the actor at 0 °C.

### Material Presets

25 built-in presets (`EThermalMaterialPreset`, plus `Custom`) with physics-based values from FLIR/NASA reference tables:

| Category | Presets |
|----------|---------|
| **Organic** | Skin (ε=0.98, fixed 37°C), Vegetation (ε=0.97) |
| **Natural** | Water (ε=0.96), Ice, Soil, Stone |
| **Construction** | Asphalt (ε=0.93), Concrete, Brick, Plaster, Wood, Glass |
| **Synthetics** | Plastic, Rubber, Fabric |
| **Paints** | PaintBlack (ε=0.95, α_s=0.90), PaintWhite (ε=0.92, α_s=0.20) |
| **Metals** | AluminumPolished (ε=0.05), AluminumOxidized, SteelPolished, SteelOxidized, CopperPolished, IronCast |
| **Special** | Blackbody (ε=1.0), SkyLWIR (fixed -40°C) |

Users can also select presets in the palette data asset via the `ThermalPreset` dropdown per class entry. Selecting a preset stamps the ε/α_s values; selecting `Custom` allows manual entry.

## Key Parameters

Air temperature, sky temperature, solar gain and sky openness are not settings of the sensor. They belong to the
world's environment: the climate profile (`UThermalClimateProfile`) and the weather volumes placed in the level,
resolved at a location, and changed at run time with `set_environment` (RS ADR-0048). The sky temperature is
derived from the air temperature and the profile's humidity (or a fixed clear-sky value), with a cloud term on top
(RS ADR-0030).

| Parameter | Description | Default |
|-----------|-------------|---------|
| `MinDisplayTemp_C` | Display range minimum for normalized outputs | -10°C |
| `MaxDisplayTemp_C` | Display range maximum for normalized outputs | 50°C |
| `ColorPalette` | WhiteHot, BlackHot, Ironbow, Rainbow | Rainbow |
| `NETD_C` | Sensor noise on the measured copy only (typical LWIR: 0.03–0.1°C) | 0°C |

### Sky openness guide

The climate profile's `SkyOpenness` (default 1.0) is the sky-view factor stencil mode uses for every pixel, and
the cap material mode puts on each pixel's own.

| Scene | Typical Value |
|-------|---------------|
| Open field | 0.5–0.7 |
| Suburban | 0.3 |
| Urban canyon | 0.1 |
| Indoor / enclosed | 0.0 |

## Output Formats

Each output names its own subfolder. The recommended defaults (`ApplyRecommendedDefaults`) are two outputs:
`raw/` (TemperatureRawEXR) and `raw_colorized/` (Colorized).

| Output Type | Default subfolder | Content | Use |
|------------|-----------|---------|-----|
| **TemperatureRawEXR** | `raw/` | Single-channel float EXR (°C per pixel) | Quantitative analysis, ML ground truth |
| **TemperatureNorm16** | — | 16-bit normalized PNG (R=high, G=low byte) | Compact storage with range metadata |
| **Grayscale8** | — | 8-bit grayscale PNG | Simulates uncalibrated thermal camera |
| **Colorized** | `raw_colorized/` | False-color PNG/JPG (WhiteHot, Ironbow, etc.) | Human visualization, QA |

### Clean and measured channels

The default `raw/` output is the clean apparent temperature: no detector stage reaches it, whatever the sensor's
noise settings (RS ADR-0048 decision 13). What an output holds is its `DebugChannel`, not its folder name; the
default, `ApparentTemperature`, is this clean channel, so `raw_colorized/` is clean too.

`debug_measured_temp` is a copy of it with the detector stages applied, in this order: MTF blur → per-pixel FPN
gain/offset → NETD → dead pixels. With no stage on it is a verbatim copy. `bExportAllDebugChannels` writes it to
`debug_measured_temp/`; an output whose `DebugChannel` is `MeasuredTemperature` writes it to that output's own
subfolder.

Every frame's metadata says what that frame got: `thermal_stats.detector` holds the keys in the table below, plus
`min_display_temp_c` and `max_display_temp_c` (a stuck dead pixel reads one of them). They are taken when the frame is
captured, and the detector stages run with exactly those values, so a `configure_sensor` of a detector setting during a
session reaches the frames captured after it, and none before it, even though export lags capture by a few ticks. Every
key is written on every frame, stage on or off. `sensor_config.json` `thermal_config` keeps the same keys as **the
session opened**.

This holds for the detector stages only. The other settings an export reads are still read live at export and are not
recorded per frame: the spectral mode and band, the source mode, and the display window, AGC,
palette and polarity. In particular the Norm16, Grayscale8 and Colorized encodings use the display window **at
export**: after a mid-session change of `MinDisplayTemp_C`/`MaxDisplayTemp_C`, decode a frame's Norm16 with care,
since `detector.min_display_temp_c`/`max_display_temp_c` are the capture-time values the dead pixels used.

| Key | Stage | Meaning |
|-----|-------|---------|
| `mtf_enabled` | MTF | the MTF blur stage is on |
| `mtf_blur_sigma_pixels` | MTF | Gaussian blur σ in pixels (0 is no blur) |
| `fpn_enabled` | FPN | the fixed gain/offset stage is on |
| `fpn_gain_sigma` | FPN | per-pixel gain spread (a fraction, RMS) |
| `fpn_offset_sigma_c` | FPN | per-pixel offset spread (°C RMS) |
| `netd_c` | NETD | temporal noise σ in °C, re-rolled every frame (0 is off; NETD has no separate switch) |
| `dead_pixels_enabled` | dead pixels | the dead-pixel stage is on |
| `dead_pixel_fraction` | dead pixels | fraction of the grid that is dead |
| `dead_pixel_mode` | dead pixels | what a dead pixel reads: `StuckCold` (`min_display_temp_c`), `StuckHot` (`max_display_temp_c`) or `Dead` (NaN) |
| `fixed_pattern_seed` | FPN, dead pixels | seed of the frozen pattern (the same sites and values every frame) |

A stage runs only when it is on and has something to do: MTF needs σ above 0, FPN a gain or offset spread above 0, dead pixels a fraction above 0.

### Decoding Norm16 back to °C

```python
value16 = R * 256 + G
T_normalized = value16 / 65535.0
T_celsius = T_normalized * (MaxDisplayTemp - MinDisplayTemp) + MinDisplayTemp
```

## Metadata Export

### sensor_config.json

```json
{
  "thermal_config": {
    "palette": "CARLA",
    "environment_at_init": {       // the world's environment at the sensor when the config was written:
      "air_temperature_c": 20.0,   // air_temperature_c, sky_temperature_c, sky_inband_c, solar_surface_gain_c,
      "sky_openness": 1.0          // solar_bulk_gain_c, sky_openness, cloud_cover and more
    },
    "min_display_temp_c": -10.0,
    "max_display_temp_c": 50.0,
    "color_palette": "EThermalColorPalette::Rainbow",
    "netd_c": 0.05,
    "mtf_enabled": false,
    "mtf_blur_sigma_pixels": 0.0,
    "fpn_enabled": false,
    "fpn_gain_sigma": 0.0,
    "fpn_offset_sigma_c": 0.0,
    "dead_pixels_enabled": false,
    "dead_pixel_fraction": 0.0,
    "dead_pixel_mode": "StuckCold",
    "fixed_pattern_seed": 1,
    "world_position_offset_disabled": false,   // Config.bDisableWorldPositionOffset as this sensor was initialized
    "thermal_draw": "scene_materials",   // material mode only: the scene's own materials drew the picture
                                         // (absent in stencil mode, and in a recording made before this way)
    "absorption_detail_strength": 1.0,   // these three in material mode only: "Detail from the surface's own colour"
    "absorption_detail_limit": 0.25,
    "shadow_memory": false,              // whether it is in force: "Shadows that fade"
    "shine_strength": 1.0,               // material mode only: "Smooth surfaces that mirror"
    "mirror_neighbours": true,           // material mode only: whether they mirror what stands around them too
    "mirror_rays": false,                // material mode only: whether rays were asked for to find it
    "mirror_rays_per_pixel": 1,
    "mirrors_from": "boxes",             // where this recording's mirrors came from: "rays", "rays_no_filter" (the grain was
                                         // left in for a test: rs.Debug.MirrorFilter 0), "boxes", "boxes_no_ray_tracing" (rays
                                         // were asked for, this computer cannot trace them), "sky_and_ground", or "nothing"
                                         // (shine_strength is 0)
    "wet_surfaces": true,                // material mode only: "Rain: wet ground and dry patches"
    "class_list": [
      { "class_id": 1, "class_name": "Road", "emissivity": 0.93,
        "solar_absorptivity": 0.85, "fixed_temperature": false,
        "thermal_preset": "EThermalMaterialPreset::Asphalt" }
    ]
  },
  "stencil_allocations": [
    {
      "allocated_stencil_id": 255,
      "original_stencil_id": 1,
      "original_class": "Road",
      "actor_name": "HotPipe_A"
    }
  ]
}
```

### Per-frame metadata

```json
{
  "thermal_stats": {
    "detected_min_temp_c": 5.2,
    "detected_max_temp_c": 42.8,
    "air_temp_c": 20.0,
    "pattern_mean_unmeasured_meshes": 0,
    "owner_physics_clock": "follow_owner"
  }
}
```

`owner_physics_clock` (ADR-0037 Amendments): what thermal physics advanced by, under an outside owner
of the time of day, when THIS frame was captured — `follow_owner` (the owner's continuous seconds) or `world_seconds`.
`sensor_config.json` carries the same field, but only the value the session opened with. No effect with no owner.

`pattern_mean_unmeasured_meshes` (ADR-0038): how many static-mesh assets this world has so far left OUT of a
per-actor sun-pattern mean because they had no usable sun-exposure table — in a packaged build, none baked or a STALE
one (each logged once as an Error; the `-run=RsBakeMeshSunTables` bake missed or predates them — a mesh that only a
runtime-spawned actor uses is in no map and must be named in the bake's `-Assets=` list, ADR-0038); in an editor build,
a mesh whose LOD0 the builder could not read (logged once as a Warning). Generated meshes (a landscape's Nanite mesh,
HLOD instancing meshes) are excluded by design and not counted. 0 is the only healthy value.

`heat_from_use` (RS ADR-0061): in a world that holds an object in use, and only there, a material-mode sensor lists each one it draws
warm, by the name `TrackedActors` gives it: `[{"actor": "Car_1", "engine": true, "speed_kmh": 40, "spots_rise_c": {"bonnet_rear": 10, ...}}]`:
the degrees at the spot's warmest point above the same surface unused. A spot that is not drawn is not listed: its part is gone, or it has
the shape of a picture that is missing, still loading, one too many or laid into an empty rectangle. A spot's name is written in lower case,
here and in the answer of `set_thermal_use`, whatever its recipe has: a packaged game keeps no letter case of a name. An object with more than 24 drawn spots has their number and the
largest rise instead of the list: `"spots": 240, "largest_rise_c": 10` (RS ADR-0062).
An object that something touched has `"prints": {"count": 2, "largest_share": 0.77}`, beside the rest or, if it is not in use, alone (RS ADR-0063). The count is of the prints it
holds whose picture, if they have one, is ready: whether the camera sees them is not looked at.

## Limitations

This sensor is designed to produce *physically plausible* LWIR imagery for ML training — not to be a thermal simulator.

| Limitation | Impact | Workaround |
|-----------|--------|------------|
| **No per-pixel shadows** (stencil mode) | Every pixel of a frame gets the same sun factor, from the sun's elevation; a surface in shade reads as warm as one in the sun | Material mode: each pixel's sun term follows the way it faces the sun, and with `bThermalUsesSunShadowDepthMap` a depth picture taken from the sun dims it in cast shadow (RS ADR-0014). In stencil mode, use `RS_Thermal` tags to set shaded actors cooler |
| **No transient heat transfer** (stencil mode) | A surface is air plus a solar term at every frame, with no memory of earlier frames | Material mode: a surface's level moves toward its equilibrium over time and keeps its heat (see "Levels" below), and an actor with a thermal component steps its own temperature. Neither mode conducts heat between bodies |
| **Class-level thermal properties** | All pixels of the same class share ε/α_s unless overridden per-actor | Use `RS_Thermal` tags for actor-specific variation |
| **No atmospheric transmission** | No range-dependent attenuation | Negligible impact below ~1km; acceptable for most scene scales |
| **No angle-dependent emissivity** (stencil mode) | Every surface reflects as a matt one, the same from every side | Material mode: a smooth surface mirrors the sky, "Smooth surfaces that mirror" below (RS ADR-0060) |
| **No spectral integration** | Broadband Stefan-Boltzmann, not wavelength-resolved Planck | Appropriate for LWIR band (8–14μm) at typical scene temperatures |
| **255 stencil ID limit** | Shared with segmentation; auto-allocation uses IDs from 255 downward | Sufficient for most scenes; logs error if pool exhausted |
| **Solar reflection invisible to LWIR** | Sun heats surfaces (modeled) but reflected sunlight is shortwave, not LWIR | Physically correct — LWIR cameras do not see solar specular |

## Material Mode — per-pixel thermal from the scene's own materials

By default the thermal sensor runs in **stencil mode** (described above): one stencil byte per pixel → 256-entry LUT lookup → Stefan-Boltzmann. Same ε / α_s / IsFixed values for every pixel of a given class. Stencil mode needs no preparation.

**Material mode** draws the thermal picture with the scene's own materials (RS ADR-0057). Each material carries a
**switch** and a **thermal side**, put there once by the scene tool. In the thermal camera's own view the switch draws
the thermal side, which writes per-pixel thermal values; every other camera and the main view draw the material as
before. No material is swapped. So a surface keeps its own shape in thermal: a leaf card's cut-out holes, a
two-sided or one-sided surface, a material that moves its vertices in the wind or pushes its depth are drawn in
thermal where the colour and label cameras draw them. Per-pixel thermal values include textures for sub-mesh
variation.

### Prepare a project once

Material mode draws only materials that carry the switch. Run the scene tool on every map a material-mode thermal
camera records, before the first recording, and again after adding content:

```
UnrealEditor.exe <uproject> -stdout -unattended -nosplash -RenderOffscreen -NoLiveCoding \
    '-ExecCmds=py <plugin>/Content/Python/thermal_scene_prepare.py'
```

It reads `<out>/scene_config.json` (`<out>`: `$RS_THERMAL_SCENE_OUT`, else the project's `Saved/thermal_scene`):

```json
{"maps": ["/Game/Maps/MyMap"], "copy_folder": "/Game/ThermalCopies",
 "libraries": ["/Game/Thermal/DA_MyLibrary"], "materials": [], "folders": [], "not_surfaces": [],
 "backup_dir": "C:/backups/thermal", "build": true, "dry_run": false}
```

and writes `<out>/scene_result.json`: every material it edited or refused (with the reason), every file it backed up
and saved, and per map the materials it still draws that carry no switch (`unswitched`). The editor exits 0 whatever
happens: read the result file. In short, the tool:

- edits each base material the maps draw: a `ThermalColumn` parameter (the material's thermal type from the
  libraries), the thermal side, and the switch between the material's own colour, metal, specular, roughness,
  emissive and opacity and its pins. Everything else of the material (normal, cut-out, vertex and depth offsets) stays
  as it is. A value typed straight on one of those pins in the material editor goes through the switch like a wired one.
  A version of the tool before 2026-12-25 put the engine's default in its place, which changed the colour picture too:
  the next run puts the typed value back (`typed_values_restored` in the material's entry of the result);
- wires the material's own colour into the thermal side and measures its mean (`ThermalColourMean`), for "Detail from
  the surface's own colour" below; an instance with a mean of its own carries it as its own parameter value.
  The result names each material and instance under what became of its mean: `colour_measured`,
  `colour_assumed` (measured, with something averaged over or tried: its mean, what, and how far each moved it), `colour_unmeasured` (it cannot be
  measured, with why) and `colour_failed` (the measuring itself failed, for instance the engine's baking module did not
  load: the value already there is kept). A material prepared by an earlier version gets that parameter and the two wires, and nothing else, at the next run;
- wires the material's own roughness into the thermal side, for "Smooth surfaces that mirror" below, also into a material
  prepared by an earlier version (`roughness_added` in its entry of the result); a material with nothing on its Roughness
  pin is told apart, and does not mirror;
- copies into `copy_folder` a base material the project cannot edit (the engine's, another plugin's) and points the
  maps' slots at the copy;
- sets the usage flags each edited material needs, so a packaged game has the shaders it draws;
- edits a landscape's material (below), and, with `materials` and `folders`, materials no map places that the game
  sets at run time;
- tags a component RS_ThermalNotSurface when one of its materials is named in `not_surfaces` (a sky dome whose
  material does not say it is a sky);
- backs up every file it changes before it saves it, into `backup_dir`, and saves nothing outside `/Game/`.

With `"dry_run": true` it changes nothing and reports what it would do; its `unswitched` list is every material a map
draws with no switch. `"build": true` first builds the plugin's own assets of the thermal side
(`Content/Python/thermal_scene_build.py`). The way back is `Content/Python/thermal_scene_restore.py <backup_dir>`, plain
Python with the editor closed: it checks every file first and changes nothing unless every check passes. A small
project takes minutes; a large city scene took about 45 minutes.

The tool refuses, and names with the reason: a material that is not a surface material, a sky material, a material
whose edit fails to compile or passes the engine's
limit of 64 textures, an alpha-holdout material, a slot of a component the actor's construction script makes, of a
packed level actor or of a distance-view (HLOD) actor (the change would not be kept there).

**What a sensor does with a material that was not prepared.** It leaves every component that draws it out of the
thermal picture (what is behind shows), never draws it in its own look, and says so: a Warning at the first
capture that leaves a surface out, `ThermalSensor[material] <sensor>: <n> component(s) left out of the thermal
picture: a material they draw has no thermal switch ... Run the scene tool ...`, naming the first components and
materials, and a log line `... now <n> component(s) left out` when the count changes. The RPC `get_thermal_left_out`
lists every left-out component of the world's material-mode sensors with the material and the reason. A material that
lacks a usage flag a component needs is left out the same way (the engine would draw it with its default material).
In editor runs the sensor also leaves out a material whose switched pin still compiles its old constant, or whose
pins the switch does not feed, and names the scene tool as the fix.

### Enable

```python
rs.attach_sensor(actor, "ThermalSensor", config={
    "Config.SourceMode": "Material",            # default: Stencil
    "Config.UntaggedFallback": "StencilClass",  # or "Ambient", or "Hide"
})
```

Or in the editor: `Config → Source → SourceMode = Material`. A material-mode sensor's `sensor_config.json` says
`"thermal_draw": "scene_materials"`.

Project settings (Realistic Sensors: Thermal Material Mode, saved in `DefaultGame.ini`): the custom primitive data
slot that carries an object's row (`RowSlot`, 35) and the bit of the view's post-process user flags that turns the
thermal side on (`ViewUserFlagBit`, 7). A project whose own materials read that slot, or whose post-process volumes
set that bit, must move it; both are built into the plugin's functions, so a change needs `thermal_scene_build.py`
and a recompile of every edited material.

### How it works

1. **One render of the temperature picture per capture**, in which the view's flag bit turns every switch to the
   thermal side. The stencil image of stencil mode is neither drawn nor read back. Two renders are optional: a depth
   picture taken from the sun just before the temperature picture (`bThermalUsesSunShadowDepthMap`, RS ADR-0014), and
   the material-type picture just after it (`debug_material_type`, RS ADR-0023).
2. **Rows, columns and the table.** Every drawn component carries a row number in its custom primitive data
   (`RowSlot`); every material carries a column (`ThermalColumn`: 0 = no type, 1 + i = the library's type i, 62 types at
   most; the table's last column is an object's heat from use). Two
   tables, written whole before each capture, give a pixel its values: the index (row, column) → a value line, and the
   values, one line per value set plus line 0, the scene line (the sun, its shadow, the terrain). The rows belong to
   the world and are shared by every material-mode sensor of it. They are worked out again only when the world
   changes (an actor, a component, a visibility, a label): the log line `ThermalSensor[material] <sensor>: rows
   resolved ...` says what and why.
3. **What a value set holds.** `Emissivity`, `SolarAbsorptivity`, `IsFixed` and `FixedTemperature_C`; pushed before
   each capture: `BaseT_C`, the surface's bulk temperature (its level, see "Levels" below); `SolarGain_C`, the
   environment's solar surface gain times the sun's atmospheric factor (0 at night) and a dilution factor that comes
   back with the surface's level; `SkyOpenness`, the environment's sky openness (an actor's thermal component can lower
   it with `svf=`); `PatternMean`, the `m` its level is solved with; and the nearby heat sources of an actor's own set.
   An actor's own set reads the environment at the actor, a shared set (one per class, type or the ambient pool) at
   the sensor. Each set is held in a dynamic instance of `M_ThermalPass`, which is never drawn: its values are copied
   into the set's line. Optional: a texture, `ThermalDataTex`, for sub-mesh variation.
4. **The thermal side computes the surface temperature per pixel.** A fixed surface reads `FixedTemperature_C`; a
   textured one reads its texture (below). Otherwise:

   ```
   T_surface = BaseT_C + α_s · SolarGain_C · Sun_Visibility · (saturate(N·Sun) · ShadowVis − PatternMean)
   ```

   `saturate(N·Sun)` is how squarely the pixel faces the sun. `ShadowVis` is 1 in the open and lower in a cast
   shadow when the sensor renders the depth picture from the sun. `PatternMean` is the mean of that sun term over the
   object's own shape. Where it is measured (an actor's own set, the landscape) the pattern averages to zero and
   the level stays the surface's mean temperature (RS ADR-0026, ADR-0027). An actor whose shape cannot be measured
   (a skeletal mesh, a mesh with no sun table) is taken for a ball, 0.25, in its level and its set alike.
   A shared set's level is solved for a flat
   surface facing up, and the set subtracts that same value, `sin(elevation)` (with no directional source, 0.25,
   which then renders nothing: the term is multiplied by a sun visibility of 0). Once the level has settled under
   that sun, every pixel reads what it would on a measured set; a flat mesh facing up and unshadowed averages to
   its level, a mesh of another shape averages below it. While the level holds another hour's share (the hour
   changed under a frozen clock with no solve, or a pinned level), a mesh that is not flat reads too cold
   (RS ADR-0027, the amendments of 2026-12-21 and 2026-12-24; "Known limits" says what still draws on a shared set).
   Small details are added on top:
   creases and noise on every path, and the pattern of nearby heat sources on an actor's own set.
5. **Output**, RGBA on a 16-bit float render target: **R = ε, G = T_surface (°C), B = the pixel's sky-view factor,
   A = validity**. B is `min(SkyOpenness, saturate((1 + N·up) / 2))`: how much sky a surface tilted like this pixel
   sees, capped by the environment's openness (RS ADR-0032). The engine cuts a material's emissive colour at 0, so
   the sign of a temperature below 0 °C is carried in B (the exact layout: `Thermal/ThermalPixelDecode.h`). A pixel
   that mirrors carries the radiance it reflects there instead of its sky view ("Smooth surfaces that mirror" below).
6. **On the CPU**, each pixel is decoded (`Thermal/ThermalPixelDecode.h`) and its apparent temperature computed: its
   own emission plus the reflected sky (8–14 µm, at the tilt read from B) and ground ("Thermal Model" above); the
   detector stages then make the measured copy. A pixel where nothing was drawn reads the 8–14 µm sky temperature.

**What the picture draws, and what it keeps out.**

- Every surface whose materials carry the switch, as its own material shapes it: holes, back faces, vertex movement
  and depth offsets as in the other cameras.
- See-through surfaces (glass, water) are drawn solid: long-wave infrared does not see through them. The nearest
  see-through surface is the one drawn.
- Not surfaces, kept out so that what is behind shows (or the sky model): effects, sprites, clouds, sky spheres and
  sky materials, decals, and meshes made only of light-like (additive or modulated) materials. A light-like slot of a
  surface adds nothing. The log lines `... component(s) are not surfaces and are kept out ...` name them.
- A landscape built on the plugin's landscape functions (`MF_Thermalize`, `MF_ThermalEnvT`) draws its thermal look
  from the table's scene line. An ordinary landscape material gets the switch from the scene tool, as a mesh's
  material does, and the terrain draws one value set for each material it draws (its type from the library, else its
  actor's, else the general one).
- Under `UntaggedFallback = Hide` an untagged mesh is not drawn unless the material library gives one of its slots a
  type.

**Leaves in the wind.** A leaf drawn by its own material sways in thermal as it does in every other camera. The setting
**`Config.bDisableWorldPositionOffset`** (off by default) holds the world still for pictures in which leaves and
grass must not move: vertex movement is off on every static and skinned mesh of the world, in EVERY sensor and the
main view, from the thermal sensor's initialization to its shutdown, meshes made later (landscape grass) included.
A mesh of another kind, or a material set to always evaluate its offset, still moves. It holds for the whole
recording: set it before the sensor starts; a change on a started sensor has no effect until the sensor is
initialized again (a session change does that when its size was set between the sessions) and logs a Warning. The
thermal sensor's own `sensor_config.json` states the value it was initialized with,
`thermal_config.world_position_offset_disabled`; the files of the other sensors, which are drawn held too, do not
record it. Game and play-in-editor worlds only. Log lines: `VertexMotionHold: vertex movement held off on every
static and skinned mesh of <world>, ...` when the setting takes hold, and `the hold on <world> ended ...` when the last
such sensor shuts down.

### Levels

A **level** is one bulk temperature the world keeps for a group of surfaces, and the unit that remembers heat: it
warms through the day, cools at night and changes slowly. The material adds the per-pixel pattern on top of it
(see above), and where that pattern's mean is measured it averages to zero, so the level is the surface's mean temperature
(RS ADR-0026).
Levels belong to the world's thermal subsystem (`UThermalWorldSubsystem`), not to a sensor. `get_thermal_levels`
reads them over the control API, and `pin_thermal_level` / `release_thermal_level` hold one at a value and let it
go. Stencil mode reads no level.

**Which surfaces get a level of their own, and which share one:**

| Surface | Its level | Its environment is read at |
|---|---|---|
| An actor with an `RS_Thermal=` tag, with no thermal component and no `RS_ThermalTex=` texture that loads | its own | the actor |
| An actor with no thermal tag or component whose slots take a palette class, a library type or an inline per-slot override | its own, one for each class, type or set of values it shows (RS ADR-0027), solved with its measured shape (a static mesh with a sun-exposure table, RS ADR-0038) or, when that cannot be measured (a skeletal mesh, a mesh with no table), as a ball | the actor |
| A slot of an actor with a thermal tag or component that takes a library type or an inline per-slot override; an object of a world packed by FastGeo, which has no actor | one per class, per library type or per distinct set of inline values, shared | the sensor |
| An untagged mesh with no class from its tags (every untagged mesh under `UntaggedFallback = Ambient`) | one ambient level, shared | the sensor |
| The landscape | one for the whole landscape; its material values are the sensor's `Config.LandscapeThermal` | the centre of the landscape's bounds |
| A landscape whose ordinary material (not built on the plugin's landscape functions) the scene tool gave the switch | taken as a mesh slot's: its material's library type (shared), else its actor's `RS_Thermal=` value set (its own), else its actor's label class (shared), else the ambient one; never a level of the actor's measured shape. One for each material the landscape draws (its own, a per-LOD one, its hole material), whatever its paint: a value set per painted layer is not in this version. A streaming proxy of a partitioned landscape with no value set or label class of its own takes its main landscape actor's. On a shared set the landscape draws a line of its own that subtracts the level's own shape factor (the sun's height: the flat sheet the level is solved for), the same value the set's meshes subtract while a sun is up | as that level's |

Not on a level: an actor whose thermal component owns its temperature (the component steps its own), and an actor
with a texture and no thermal component (its `BaseT_C` is the air temperature at the actor). A surface with a fixed
temperature has a level, held at that number; its pixels read the number itself. Under `UntaggedFallback = Hide` an
untagged mesh is not drawn, unless the material library gives one of its slots a type.

**How a level changes over time.** The world's thermal clock advances with the game's ticks at the world's
time-of-day rate; a rate of 0 freezes it (`advance_thermal_seconds` advances it by an exact span). At each advance every level moves toward its equilibrium
temperature: `T ← T_eq + (T − T_eq) · exp(−dt / τ)`. The time constant `τ` is the material's inertia (`Fast`
2 minutes, `Medium` 30 minutes, `Slow` 4 hours), scaled by the wind; for a material with ground heat storage it is
derived from that storage instead (RS ADR-0028). A level advanced for the first time starts at its equilibrium. A
pinned level holds its pinned value, and a released one moves on from it; a material with a fixed temperature holds
that temperature. A change to a released level's material values that alters its physics restarts it at the new
equilibrium.

**Where the sun, shade, climate and weather enter.**
- **Climate and weather:** the environment at the level's point (the table above): the world's climate profile,
  then every weather volume that covers the point, in priority order; a volume can carry its own climate profile
  (a climate zone) and its own weather. A world in which nothing sets a climate runs on a default climate
  profile's values and logs a `[NoClimate]` warning once. The level's balance takes the air temperature, the sky temperature (from
  air, humidity, cloud and precipitation, RS ADR-0030), the wind, and how much sky the material sees (its
  `SkyViewFactor`, `skyview=` in a tag). A level takes no surface condition such as wetness.
- **Sun:** the level holds the mean share of the sun its surface gets:
  `SolarBulkGain · α · m · sin(elevation)^(k−1)`, where `m` is the mean of `saturate(N·Sun)` over the surface the
  level stands for: the landscape's terrain or one actor's shape, measured, or else `sin(elevation)`, the value
  for a flat surface facing up, which is what every shared level gets (RS ADR-0027). An actor's own level
  whose shape cannot be measured takes 0.25, the value for a sphere.
- **Shade:** a level traces no shadow of its own. Shade enters per pixel, through `saturate(N·Sun)` and
  `ShadowVis` in the pattern, so a shaded pixel reads below its level. The landscape is the exception: its level
  counts the share of terrain in cast shadow. A thermal component (not a level) traces its own sun visibility.

### Detail from the surface's own colour

In material mode each pixel's own colour moves its absorptivity (`α_s`, the share of sunlight it takes up): lane
paint, a tar patch and the bricks of a wall show in the picture by day, because what is darker than the material's mean
takes up more and runs warmer in the sun, and what is paler less. The difference follows the sun with the surface's own
lag and fades after sunset; over heavy ground a little of it lasts into the night (RS ADR-0058). It is on by default.
With `Config.AbsorptionDetailStrength` at 0 a surface has one absorptivity, and all of it reads its one temperature.

| Setting | Meaning | Default |
|---|---|---|
| `Config.AbsorptionDetailStrength` | Change of absorptivity per unit of linear luminance, 0 to 1. 1 = a pixel absorbs what its colour does not reflect; 0 = off | 1 |
| `Config.AbsorptionDetailLimit` | The largest change either way | 0.25 |
| `AbsorptionDetail` of a thermal type (a library type, a palette class, an actor's component) | A multiplier on the strength for that material | 1; 0 in the presets `Vegetation`, `Skin`, `Glass` and `Water` |

```python
rs.attach_sensor(actor, "ThermalSensor", config={"Config.SourceMode": "Material"})   # with the detail
rs.attach_sensor(actor, "ThermalSensor", config={
    "Config.SourceMode": "Material", "Config.AbsorptionDetailStrength": 0.0})        # without it
```

- **Off (strength 0) is the picture without the feature**, byte for byte. In material mode `sensor_config.json` always
  carries `absorption_detail_strength`, `absorption_detail_limit` and `shadow_memory` (the next section). An older
  recording may lack them: a missing key means off.
- **Materials must be prepared by a scene tool of this version.** One prepared earlier is drawn as before, and the
  sensor says once how many it met (editor runs; a packaged game cannot tell).
- **A material keeps its average over all the surfaces that draw it:** the shift is counted from its mean colour, which the
  scene tool measures on the meshes of the map, by their area, with their own texture coordinates, normals, vertex colours and places; of a masked
  material over what its cut-out leaves. One mesh, or a view, can be darker or paler than that mean, and then runs warmer or
  colder as a whole, by the limit at most. Run the tool again after a large change of a scene.
- **What the tool averages over.** Many copies of one mesh often take their tint from a number of their own. The mean is then the average over them: over an
  instance's random number at four values between 0 and 1, and over the custom data the map's own instances and objects have, by their area (of more than
  16 different ones, 16 spread evenly over them). One copy can then be darker or paler than the mean, and runs warmer or colder by the limit at most.
- **What the tool tries.** The side a surface is looked at from, the camera's distance, the place on the screen, and custom data that nothing in the map has
  because only the running game gives it (tried at 0, 0.5 and 1, all numbers together and one by one) are not known when it measures. Where the mean moves
  by no more than 0.05 over all of these it is used; else it is not. A paint that the game gives each car as such a number is no colour of the material: it is
  not measured. `colour_assumed` says what was averaged over and what was tried, and how far each moves the mean. Decals are left out.
- **A colour that cannot be measured** (the mean moves by more than that over what was tried; or it reads a landscape's layers, a runtime virtual
  texture, the scene's depth; or a mesh that draws it stands more than 20 km from the world's origin) gives
  no detail: the surface reads its one temperature. The scene tool names each such material with the reason
  (`colour_unmeasured`). If you know the mean luminance (linear) of its colour, set it as the material's scalar
  parameter `ThermalColourMean`: the detail is then on. The next run of the scene tool sets it back to -1.
  An instance outside the project's own content cannot be written: it is named there too and reads its parent's mean, so
  one of another colour than its parent can shift as a whole, by the limit at most.
- **A material that no map of the run places** (`materials` and `folders` of the config) is measured on a flat square, one tile of its
  texture, with a mesh's vertex colour taken as white (`colour_assumed` names it). One whose colour reads the surface has no detail.
- **A colour changed while the game runs** on a dynamic material instance keeps the mean of the material or instance
  it was made from: painted darker, the surface runs warmer as a whole. Set the instance's scalar parameter
  `ThermalColourMean` to the new mean luminance (linear) with it.
- **No detail** on a surface whose temperature is given: fixed, textured, pinned, a heat source.
- **Leaves, skin, glass and water** have it off because their visible colour says little about the sun they absorb. A
  library or palette saved before this setting existed reads 1 for every type. Each sensor names those of its types that
  were made from one of these presets, once per table, with the command that sets them to 0
  (`ExternalAssets/rs_client/scripts/edit_thermal_library.py --asset <table> --set <Type>.AbsorptionDetail=0`). A type
  whose preset is `Custom` it cannot judge, nor does it look at the values an actor's thermal component carries (its own
  or its slot overrides'): set leaves, skin, glass and water by hand there.
- **A frozen clock has no history.** Set to an hour after sunset with no march there (`thermal_diurnal_spinup`,
  `advance_thermal_seconds`), a level starts at that hour's balance: a surface without ground has no detail then, and
  one on ground only the little that its ground gives, which starts at the mean of the day.
- **Landscapes** whose material calls the plugin's own function `MF_Thermalize` have no such detail in this version. A
  landscape drawn by an ordinary prepared material has none either where it blends paint layers, whose colour cannot be
  measured.

### Shadows that fade: shadow memory

By default a surface in material mode shows the sun's shadow of this instant, at its full depth at once. With
`Config.bShadowMemory` on it remembers: ground a car was parked on stays cool after the car has left and warms up over
hours, a place a shadow has just reached is still warm. How fast follows from the surface's own time constant and ground
(RS ADR-0059).

```python
rs.attach_sensor(actor, "ThermalSensor", config={
    "Config.SourceMode": "Material", "bThermalUsesSunShadowDepthMap": True, "Config.bShadowMemory": True})
```

- **Off is the picture of before**, byte for byte. `shadow_memory` in `sensor_config.json` says whether it is in force:
  without the sun's shadow map, or in a second world of the process, the switch does nothing and the key is `false`.
- **It needs the sun's shadow map** (`bThermalUsesSunShadowDepthMap`); without it the sensor warns once.
- **Run the clock with captures in between.** While it runs, a shadow map is kept every 5 simulated minutes, 11 at most
  over the past 7.7 hours. Advance in steps of an hour or less: over a longer gap nothing was seen.
- **A past nobody saw is assumed, not known.** At the first capture, and after `set_time_of_day`,
  `thermal_diurnal_spinup` or a solve, the past is built from what stands in the scene now, along the sun driver's path.
  A car standing there then counts as having stood there all day, and one that has gone never was. The log says so once.
- **Parked and passing.** An object that has not moved since the last kept map is in the next one; one that is moving,
  and an animated figure, leaves no trace. The shade under a moving thing shows at about a fifth of the instant one, at
  any speed; under a fast car the true value is smaller. That holds within the kept maps' reach only (105 m around the
  spot the view looks at, measured across the sun's direction): beyond it, it can be as deep as the instant one. The
  surface of an object that itself moved in that time shows the shadow of the instant.
- **A car that leaves within 5 simulated minutes of the assumed past leaves no patch**: it is taken for passing. So a
  real-time recording shorter than 5 minutes shows none.
- **Under a stopped clock** no map is kept. With a sun driver the past is still assumed along the sun's path, so the
  picture is the remembered one. Where nothing aims the sun along a path, a still scene shows the instant shadow (to
  0.06 °C). An object moved or spawned after the first capture keeps a shadow of about a fifth of its depth.
- **A moving opaque object marked `RS_ThermalNotSurface`** casts its shadow in the live map only: about a fifth of the
  instant depth, or all of it in an otherwise still scene under a sun without a path.
- **Under an outside time owner whose physics runs on world seconds** (`rs.Thermal.OwnerPhysicsClock world_seconds`) the
  past is assumed again when the hour leaps by more than a minute between two captures. Smaller steps are not noticed and
  not added up.
- **Accuracy**, against the exact answer of a thick solid, on the test street's asphalt: 0.6 °C rms, 1.1 at the 95th
  percentile, 7.8 at most (the shadow of the instant: 3.9 rms, 16 at most). At a shadow's rim, within about 2 pixels of
  its edge, it can be several degrees off: 18 % of the shaded pixels were off by more than 1.5 °C at some time of the
  day, 1.7 % by more than 3. The first minutes after a shadow has moved off are answered too fast. A patch can deepen a
  little as maps are exchanged: single pixels by up to 0.75 °C in one step, its mean by 0.04 (15:00 to 17:00). Late in the
  day the patch of a car that stood for more than 7.7 hours warms in one step soon after it leaves: 1.1 °C on asphalt and
  2.3 on concrete in a model at 17:00. No real measurement was compared.
- **Limits:** a past shadow is drawn from texels of 20 cm; 7.7 hours after sunset nothing is left; a thin sheet with a time
  constant of a few minutes is not resolved; moving instances of an instanced mesh are not noticed, nor is an object of
  static mobility hidden at run time, unless it is animated; fixed, textured and pinned surfaces have no memory.
- **One view.** The kept maps follow the view of the first sensor that switched it on. Where that view moves on (by more
  than 50 m), the new place's past is assumed, one map a capture, 11 in all. Until then, and for a second sensor that
  looks elsewhere, the live shadow stands for the past: never deeper than the instant one, but for shade that kept maps do
  show there, and too deep where the shadow moves. On the test street's road, at 14:15: 17.4 °C, where the instant shadow has
  20.0 and a history built there 15.3 (under a tree 15.4 against 9.1); at 17:00: 6.6, 6.6 and 1.9.
- **Cost:** 48 MB of video memory for the world while a sensor has it on, one extra depth render each time a map is
  kept, and 11 in one frame when the past is assumed, also when something moves within 5 simulated minutes of that. On a
  small street at 1920 × 1080 (one desktop card, clock held): 0.1 ms of GPU time a frame; 0.4 ms more, with 5 ms of
  render thread, in a frame that keeps a map; 4.5 ms more, with 21 ms of render thread, in one that renders 11. One world
  per process: a second one shows the shadows of the instant, with a Warning.
- **Landscapes** whose material calls the plugin's own function `MF_Thermalize` have no memory. A landscape drawn by an
  ordinary prepared material has it.

### Smooth surfaces that mirror: shine

In material mode a smooth surface mirrors: it reflects more the flatter it is seen, and what it reflects is the sky, the
ground, or the wall, car or person that stands in one direction. A clear sky is cold, so a windscreen, a bonnet or a wet
road looks colder than it is (RS ADR-0060). How smooth a surface is, is the roughness of its own material: the rougher it is, the wider
is the part of the sky it mirrors. At a flat view most of that part is higher up, where the sky is colder; from above it takes in
more of the low, warmer sky. It is on by default; `Config.ShineStrength` 0
turns it off, and every surface then reflects as a matt one.

```python
rs.attach_sensor(actor, "ThermalSensor", config={
    "Config.SourceMode": "Material", "Config.ShineStrength": 0.0})      # off; 1 (the default) = the surface law alone
```

On the test street, camera at 1.6 m, clear sky, the temperature the camera sees (its mean) without and with shine:

| Mean apparent temperature, °C | noon | 19:00, an hour after sunset | 03:00 |
|---|---|---|---|
| Windscreen, from ahead | 44.9 → 41.7 | 21.4 → 19.2 | 13.6 → 11.0 |
| Car door, from the side | 32.9 → 33.0 | 22.7 → 22.8 | 15.0 → 15.1 |
| Side window | 41.4 → 40.9 | 22.0 → 21.3 | 14.3 → 13.5 |
| Wet strip of road (roughness 0.05), 4 to 14 m ahead | 42.6 → 37.7 | 27.0 → 24.8 | 17.9 → 14.9 |

The door mirrors the horizon, whose sky is near the air's temperature, so it hardly changes. (Measured before 2027-01-01. Since then a
mirror shows the mean of the sky over all it looks at, and not the sky of one direction: surfaces as smooth as these change little, a
rough one seen at a flat angle reads colder, a road after rain by up to about 4 °C near the horizon, and one seen from above a little
warmer. A recording does not say which it has.)

- **Off (strength 0) is the picture without the feature**, byte for byte. `shine_strength` in `sensor_config.json` is the
  strength the sensor was set to (at most 1); an older recording lacks the key, which means 0.
- **What stands around is mirrored as boxes** (RS ADR-0065), by default: a house front is one box, a car a handful, each side
  with one temperature, and on it the windows and doors that differ by more than 3 °C and the warm parts of an object in
  use. A rough surface mirrors them with soft edges. `Config.bMirrorNeighbours` False mirrors sky and ground alone, the picture
  of a version without neighbours but for rounding;
  `mirror_neighbours` in `sensor_config.json` says which it was, and a recording without the key had sky and ground alone.
  At most the 64 boxes that show most from the camera are mirrored. The log says once how many things stand around and how
  many are listed. A packaged game takes a mesh's boxes from the baked sun tables (RS ADR-0038): bake them again after
  updating from a version without this, or a mesh is mirrored as its collision shapes or its bounds.
- **`Config.bMirrorRays` mirrors things in their true shape** (RS ADR-0067; off by default). Each mirroring pixel sends
  `Config.MirrorRaysPerPixel` rays (1 to 64) through the engine's ray tracing scene in place of the search of the boxes, and
  mirrors what they meet: the car with its wheels and windows, a person in the pose of the same picture. A filter takes out most
  of the grain that few rays leave; on rough wet ground a little is left, about 0.1 °C with one ray a pixel, as fine spots that
  change from picture to picture. Twice the rays leave about two thirds of it and cost more. It needs `Config.bMirrorNeighbours`, Direct3D 12 and so Windows, a graphics card that traces rays, and
  `r.RayTracing=True` in the project; a computer that cannot trace, **a Linux one always**, shows the boxes and says so once in
  its log. So it is with the console variables that keep rays
  from a capture (`r.RayTracing.Enable`, `.SceneCaptures`, `.AllowPipeline` or `.ForceAllRayTracingEffects` at 0) and with
  `r.RayTracing.Nanite.Mode` other than 0. `mirrors_from` in `sensor_config.json` says what a
  recording's mirrors came from; one without the key had boxes, or what `mirror_neighbours` says. **People and other animated
  meshes need `r.RayTracing.Geometry.SkeletalMeshes` at 1**: the engine's Global Illumination quality Medium sets it to 0, and
  then no mirror shows them; the log says so once. Terrain is mirrored as plain
  ground, a thing with a temperature picture of its own as one even temperature, a leaf with holes as if it had none, and the
  engine leaves out what is far and small (ADR-0067, Limits).
- **Surface temperatures do not change** (`debug_surface_temp`), nor the energy balance.
- **Materials must be prepared by a scene tool of this version.** One prepared earlier does not mirror and is drawn as
  before; the sensor says once how many it met (editor runs; a packaged game cannot tell).
- **It needs a roughness.** A material with nothing on its Roughness pin does not mirror, though the engine draws it as 0.5:
  put a value on the pin to say how smooth it is.
- **A world without a climate** mirrors the sky of a default climate profile, and its log says once that nothing sets a
  climate (`[NoClimate]`): give the world a climate profile.
- **To close a pixel's radiance** use `debug_reflected_env_temp`, the temperature of what the pixel reflects:
  `L = eps · B(T) + (1 − eps) · B(T_env)`, with `eps` from `debug_emissivity` (the emissivity in force: lower at a flat
  angle on a mirroring pixel), `T` from `debug_surface_temp` and `B` the radiance of the sensor's spectral mode. (A
  matt pixel of emissivity 0.99 or more reads its surface temperature, with no reflected part.)
  `debug_sky_view_factor` is NaN on a mirroring pixel. `bExportAllDebugChannels` writes the new channel while the
  strength is above 0; an output whose `DebugChannel` is `ReflectedTemperature` writes it always.
- **A wet road** in rain mirrors by itself ("Rain", below). One that is to be wet in any weather is a road whose material has a low
  roughness (0.05), or a world with `wetness_frac` 1.
- **Limits:** a neighbour is a box, and an open door or gate shows as wall, and so does a window or a door set back behind the face
  of a wall that is one mesh with openings; a hot neighbour is mirrored only up to a limit, 56.9 °C with air of 15 °C and a sky of
  -60 °C (RS ADR-0065); normal maps are not used; the
  roughness is the one the eye sees, and a surface is smoother to a thermal camera; car paint with a clear coat mirrors by the roughness of the layer under it; the sky model is warm near the
  horizon, where a flat view mirrors; landscapes whose material calls the plugin's
  own function `MF_Thermalize` do not mirror.
- **Cost**, on one desktop computer: no difference in GPU time beyond the spread between runs (7.1 ms with and without, the
  test street at 1920 × 1080, three runs each way). About 0.2 ms of the game thread per sensor in a capture before which the
  air, the sky or the ground's temperature changed, so in every capture while the thermal clock runs (four runs each way; the
  work does not depend on the picture size); none under a still one. The sky's mean takes 0.5 ms on the card at 1920 × 1080 where
  a wet road and cars fill most of the picture. The neighbours cost 0.7 ms more on the card, at 1920 × 1080
  over a wet road with 64 boxes listed, and 0.3 to 1.4 ms of the game thread in a city block (RS ADR-0065).

### Rain: wet ground and dry patches

In material mode rain wets what it falls on: the ground, roofs and bonnets get cooler, take up a little more sun, and mirror the
sky and what stands around them. When the rain stops they dry: asphalt in about an hour of summer afternoon, metal sooner. What has something over
it stays dry, so there is a dry patch where a car was parked through the shower (RS ADR-0066).

```python
rs.thermal.set_environment({"world": {"weather": {"precipitation_rate_mm_per_h": 5.0}}})
rs.thermal.advance_thermal_seconds(600.0)     # ten minutes of rain; without time nothing gets wet
rs.thermal.set_environment({"world": {"weather": {"precipitation_rate_mm_per_h": 0.0}}})
```

- **By hand:** `{"weather": {"wetness_frac": 1.0}}` wets the ground at once and keeps it wet, 0 keeps it dry whatever falls, and `None`
  leaves it to the rain again. A climate profile and a weather volume have it too (`Wetness_frac`).
- **On by default.** `Config.bWetSurfaces` False draws the surfaces dry; `wet_surfaces` in `sensor_config.json` says which it was. While
  nothing is wet the picture is the same either way, byte for byte.
- **How much water a surface holds** is `WaterHold_mm` of its thermal material: 0.25 mm on asphalt, 0.05 on metal, none on skin.
- **`get_thermal_inputs`** gives a wet level an entry `wet`: its water in mm, the share of it that is wet, its temperature. The
  level's other values are those of the dry surface.
- **A car counts as parked** once it has stood for 5 simulated minutes. One that leaves within 5 minutes of the first picture of a
  shower leaves no patch.
- **Limits:** rain falls straight down, so walls stay dry; nothing flows or splashes; ground that a car comes to stand on turns dry at once;
  mirrors show the surroundings dry; wet ground in the shade can read up to 3.5 °C off; a glass roof covers nothing, and a gap up to 0.4 m wide
  in any other roof lets no rain through; the cover is known within 105 m of the spot the first camera looks at; an object with
  a thermal component of its own is wet only while it rains, and the tags `RS_SurfaceCondition` and `RS_WeatherShelter` act on such objects alone;
  a landscape whose material calls `MF_Thermalize` gets no film.

### An object in use: heat from use

A car on the road is warm where it is used: the grille and the bonnet, the tyres, the wheels where the brakes sit, the exhaust.

**A labelled car that drives is warm by itself.** In material mode an actor labelled as a car for segmentation (`RS_Seg=Car`) needs no thermal tag: once it is
seen to drive, faster than 3 km/h, it is warm as a car that has driven at that speed for long. That takes five even moves in a row that go on as a car's do, or ten uneven ones, so it is warm from the sixth picture after it set off
at a steady speed, and within a second where it eases in. A render that starts together with its sequence has those pictures cold: begin the sequence a little earlier, or tag the car. A car that a script only
places, in one call or some, or puts somewhere else in every picture stays cold. It stays warm
when it stops: its engine idles for two minutes of the thermal clock (`LabelledVehicleIdle_min`), then goes off, and runs again when it
drives on; hours later it is cold and counts as one that never drove. Where the thermal clock stands, a car keeps the warmth of the speed of its first second: let the clock run, or tag it with `speed=`. A car that never moves stays cold. To keep one car out, tag it `RS_ThermalUse=off`; to switch it off for the project:

```ini
[/Script/RealisticSensors.ThermalWorldSubsystem]
bWarmLabelledVehicles=False
```

Any other `RS_ThermalUse=` tag, a component made by hand and `set_thermal_use` go before the label. A car moved by a Level Sequence, by physics or by a script counts; one
whose bones alone move away from its actor does not, nor do many cars drawn as instances of one mesh, nor a wheel or a door that is an actor of its own, attached to its car. Which way round it is, the wheels its
model names say (`wheel_front_left`, `WheelRR`), else the way it drives: a car that backs out of its place first is warm at the wrong end until it has driven some
metres forward. The log says it for each car: `Heat from use on 'Car_3': Car by its label Car, seen to drive at 38 km/h, its front +X (the way it drives), ...`. Trucks,
buses and people have no recipe yet; a recipe of your own can stand for their labels (`ForLabels`, "Recipes of your own" below). Each car takes one of the 256 heat lines from when it first drives until it is cold again; 20 driving cars cost 0.7 to 0.9 ms of the game thread a frame, roughly
measured on one machine. The rest: RS ADR-0064.

**One tag on the actor** says it for any car, one that stands too (RS ADR-0061):

```
RS_ThermalUse=Car                      the engine runs, and the speed is the one the actor is seen to move at
RS_ThermalUse=Car,speed=40             ... or 40 km/h, wherever it stands
RS_ThermalUse=Car,parked=5             its engine went off five minutes ago, after a drive through town
RS_ThermalUse=ElectricCar,rise=0.5     tyres and wheels, hardly any bonnet; every rise halved
RS_ThermalUse=off                      not in use, whatever its label says
```

`Car` and `ElectricCar` are **recipes**: which parts are warm, how warm at which speed, how fast. They are data in an asset,
`/RealisticSensors/SensorPresets/Thermal/Use/DA_ThermalUseRecipes`, and a project adds its own (RS ADR-0062; "Recipes of your own" below).

| Key | Values | Without it |
|---|---|---|
| (first) | the name of a recipe: `Car`, `ElectricCar` or one of the project's own | the tag is refused, and the Error lists the names |
| `engine=` | `on`, `off` | on |
| `speed=` | km/h, 0 or more | the actor's own movement, smoothed over about a second; a jump (above 100 m/s) does not count |
| `parked=` | minutes, 0 or more; not with `engine=on` or a `speed=` above 0 | not parked |
| `rise=` | a factor on every rise, 0 or more | 1 |
| `front=` | `+x`, `-x`, `+y`, `-y`: where the model's front points | `+x` |

A tag with a part it does not know is an Error and applies nothing. The rises, in °C above the same surface of an unused car;
a star is a placeholder, for which no measurement was found (the sources: the recipe's own note in the asset, and RS ADR-0061):

| Spot | standing, engine on | town, 40 km/h | motorway, 110 km/h | takes |
|---|---|---|---|---|
| bonnet: a patch at its rear / the rest | 24 / 12 | 10 / 5 | 6 / 3 | 2 min behind the engine, which warms in 10 min* and cools in 60 min* |
| grille | 18 | 18 | 18 | 0.5 min* behind the engine, which cools here in 20 min* |
| tyres | 0 | 12 | 22 | 6 min to warm, 20 min to cool |
| wheel centres | 0 | 25 | 15 | 6 min* to warm, 20 min to cool |
| exhaust tip | 25 | 30 | 50 | 4 min to warm, 8 min to cool |
| underbody and silencer | 25 | 25 | 25 | 4 min to warm, 10 min to cool |
| electric car: wheel centres / bonnet | 0 / 2* | 10 / 1* | 6 / 1* | as above |

- **A car that has just parked has a warmer bonnet than one that drives**: the engine is still hot and no wind cools the bonnet. It
  is warmest some six minutes after the stop, then fades over an hour or two.
- **Everything moves on the thermal clock.** The first state is a settled one: at `speed=`, as `parked=` says, or at the speed the
  car is first seen to move at. So a car that drives when the recording starts is warm as driven, with the clock frozen (a rate of 0)
  too. That takes one step of the world's time: a picture taken before the world has moved shows the car standing. With the clock
  frozen nothing changes after that, whatever the car does: one that starts to drive later stays cold until
  `advance_thermal_seconds` moves it on. A solve or a spin-up of the scene leaves it as stated.
- **A car that comes later** is read too: spawned while the game runs, or in a level that is streamed in, it is warm from the next picture
  on. So are the other thermal tags of such an actor (`RS_ThermalSource=` and so on).
- **Where the spots sit: where the model says, else where they are guessed.** A part is found by its name: a mesh component, an empty scene
  component, a bone or a socket whose name holds one of the recipe's words (upper and lower case are the same).

  | Part of `Car` | Words | Guessed at |
  |---|---|---|
  | hood | hood, bonnet | the front quarter of the length |
  | grille | grille, grill, radiator | the middle of the front, between the headlights |
  | exhaust | exhaust, tailpipe | the rear, low on the left |
  | underbody | underbody, undercarriage | the middle of the bottom |
  | wheels | wheel, tire, tyre (not steer, arch, well, house, base) | the four corners |

  A name that holds camera or sensor is no part. **A mesh** gives the part its own box, and **a bone** the box of what it moves: of the vertices that follow
  it, else (a packaged game often cannot read them) of the bones below it; where neither tells a size the part is guessed, and rides on the bone. **An empty component or a socket** has no size: the part is
  then as large as the guess, times its own scale (not that of the bones above it), and turned as it is turned; one that is not turned looks along the vehicle's
  front. **Every match counts**: `exhaust_left` and `exhaust_right` are two exhausts; two parts of the same name count once, the first.
  A mesh that is hidden when the spots are placed names no part, nor do its bones and sockets. What is not named is guessed from the box of all the
  actor's meshes by the proportions of an ordinary car, which on a car with large wheels or a short tail misses the tyres a little.
  The log says once for each object how each part was found: `hood by its name 'hood' (component); exhaust guessed; ...`.
  Parts are looked for once; a recipe that found none at all is tried again when the actor gets another component.
- **At run time:** the RPC `set_thermal_use` (`rs.thermal.set_use(actor, engine=False, speed_kmh=0)`) changes the state and answers with
  each spot's rise; with only the actor it just reads. In Blueprint and C++: `UThermalUseComponent`.
- **Spots of your own on one object:** put a `UThermalUseComponent` on the actor by hand, `Recipe` = None, and list them: a place, a size, a shape, three
  rises, the time constants, what the spot rides on, and `OnlyType` for the slots of one library type alone. The list can change while the
  game runs: a spot whose name stays keeps its warmth. A spot whose part is gone (a wheel that came off) is not drawn until it is back.
- **A picture as a spot's shape:** `Shape` = Picture and a texture in `Picture`, a hand's outline say: its red channel, 0 to 1 and not
  sRGB, times the rise. The spot's X points to the picture's right and its Y down. `PictureLay` says how it is laid on:

  | `PictureLay` | What it does | The spot's size (half) | For |
  |---|---|---|---|
  | Flat | thrown onto the surface as a slide projector does, along the spot's Z, which points from the surface to where it is thrown from; on a round surface it stretches towards the sides | X, Y: the picture's; Z: how deep it reaches | a wall, a door, a floor |
  | Wrapped | wrapped round: the spot sits on the axis of the pipe, which is its Y, and its Z points to the picture's middle | X: half its width along the surface; Y: half its height; Z: the pipe's radius | a pipe, an arm, a bottle |
  | ByTexture | by the model's own texture layout (UV 0): the picture fills the rectangle `LayoutFrom` to `LayoutTo` of it, all of it unless you say otherwise | the box outside which nothing is warm | a shape with a good texture layout of its own |

  Flat and wrapped, a picture warms only what faces it, never the back of a thin wall or the inside of a pipe; wrapped, only a surface within half a
  radius of the pipe's. `SoftEdge` is then the share of that depth over which it fades; ByTexture does not read it.
  A render target works too: it is read again at every capture, at its full size (its own mips
  are not used, so they need not be filled). A sensor uses at most 64 different pictures at a time, each at 256 x 256; the spots of any
  more are not drawn, with one Warning.
- **The first frame has its pictures.** A recording's start waits until the pictures of the warm spots are streamed in at full size, 10 seconds
  at most; a read from the disk that has begun by then is still waited for to its end. If one is late, each sensor says so in one Warning, and the
  next recording does not wait for that picture again until it has been ready. A spot that appears during a recording may still lack its picture for some frames; one
  that is still not there after 300 captures gets one Warning, which says why that may be.
- **What many spots cost** (one sensor of 1920 x 1080, a wall that fills the frame, on an RTX 4090): 240 pictures side by side add 0.6 ms
  to a capture on the graphics card while it idles at a low clock, 0.15 ms at its full clock, and 0.15 ms on the game thread. Spots that lie on one another cost far more: 240 on one place, each filling the frame, 3 to
  5 ms on the card.
- **Where spots overlap** the warmest counts; they are never added up.
- **A tag counts more than a component made by hand:** its settings replace the component's when the tags are read (at the start of play, by
  `set_actor_tags`, by a rescan); an actor spawned later keeps its component as it is. Of several good tags the first counts.
- **`debug_surface_temp` contains the rise**, so do the temperatures the camera sees. It is not added to a surface with a fixed
  temperature or a temperature texture.
- **Each frame's metadata** says what was drawn: `heat_from_use` ("Per-frame metadata" above).
- **Limits.** Stencil mode does not draw it (one Warning). At most 240 spots an object. One sensor has room for 256 objects of up to 24 spots each; an
  object with more takes the room of one for every 24. Where the room runs out the objects nearest to the camera are drawn, each whole,
  and the others as unused, with one Warning (one that is drawn warm stays so until another is a tenth nearer). Wheels that are actors of their own get no heat from the
  car's tag. A car whose meshes have no height, length or width is not drawn warm (one Warning). Not modelled: the warm patch on the road under a car, tyre tracks, hot air, the ribs of a bonnet, wind on a parked
  car, brakes heated by the car's real braking, a warm person or building.
  On a model that names no bonnet and whose windscreen reaches far forward, part of the bonnet's warmth lies on the glass.
- **Cost:** about 0.3 ms of the game thread for eight cars, per sensor and capture; nothing measurable on the graphics card.

#### Recipes of your own

Make a Data Asset of the class `ThermalUseRecipes` in your project, add your recipes to it, and name it in `Config/DefaultGame.ini`:

```ini
[/Script/RealisticSensors.ThermalWorldSubsystem]
UseRecipes=/Game/Thermal/DA_MyRecipes.DA_MyRecipes
```

A packaged game gets it without another line. `ForLabels` lists the segmentation classes a recipe stands for (`Truck`, `Bus`; a recipe named as one of the plugin's, `Car`, replaces that one's labels too, by none if its list is empty): an object of such a class
is then warm by itself once it drives, as a car is; a recipe of yours goes before the plugin's there too. `off` is no name for a recipe. To change the car's figures, copy the recipe `Car` from the plugin's asset into yours and change
it there: a recipe of yours goes before the plugin's of the same name, and an update of the plugin does not undo it. A recipe has **parts**; a
part has its `Words` and `NotWords`, a guess (`bGuess`, `GuessPlace` from the nose, the left and the bottom, `GuessHalfSize`, all shares of the
model's length, width and height) and its **spots**. A spot's `Place` and `HalfSize` are shares of half the part's box: `Place` (1, 0, 0) is
the middle of its front face, `HalfSize` (1, 1, 3) is as long and wide as the part and three times as high. Let a spot reach well past a thin
part: only what lies inside it is warm. While the editor is open a change of the asset is taken at once.

**An ordinary car.** The model names nothing. Tag it `RS_ThermalUse=Car,speed=40`. Everything is guessed, and the
log says so; if a wheel is missed, put an empty component at each hub.

**A van with its engine at the back.** The same tag. Put an empty scene component `hood` on the middle of the engine's lid, turned by 180
degrees so that its X points to the back, and one `exhaust` at the pipe's end. The bonnet's warmth is now there and no longer at the front.
The grille is not named, so it is still guessed at the nose, which is right for a van with its radiator there. If the radiator is at the back
too, put a third one, `grille`, where the air comes out of it: then the nose stays cold.

**A generator.** It has a motor in its left half and a pipe on top, and no wheels. A recipe `Generator` with two parts:

| Part | Words | Guess | Spot |
|---|---|---|---|
| motor | motor, engine | place (0.5, 0.25, 0.4), half size (0.4, 0.25, 0.35) | Box, `HalfSize` (1.1, 1.1, 1.1), 30 °C at every speed, needs the engine, warms in 600 s and cools in 3600 s |
| pipe | exhaust, pipe | none (`bGuess` off): a model that names no pipe has none | Ellipsoid, `HalfSize` (1.5, 1.5, 1.5), 80 °C, needs the engine, warms in 120 s and cools in 480 s |

Tag it `RS_ThermalUse=Generator`, or `RS_ThermalUse=Generator,parked=10` for one that was switched off ten minutes ago. (These figures are made
up for the example.)

**A pipe with a hand on it.** A recipe `HandOnPipe` with one part that has no words, so that it is always guessed, at the whole of the model:
place (0.5, 0.5, 0.5), half size (0.5, 0.5, 0.5). Its spot has the shape Picture with your picture of a hand and `PictureLay` = Wrapped.
For a pipe of 14 cm that stands upright and a hand 20 cm wide and high, seen from the model's front: `Turn` so that the spot's Z points to
the front and its Y down (roll 90, pitch 0, yaw -90), `HalfSize` X = 10 / 7 (half its width, by the pipe's radius), Y = half its height by half
the pipe's length, Z = 1 (the radius itself).

### Prints: the warmth a touch leaves behind

Something warm or cold touches a surface and goes away; its print stays, blurs and fades (material mode, RS ADR-0063). You say what touched where, how
warm it was and for how long. How strong the print is and how it fades is worked out from that and from the material that was touched, and it removes itself
when nothing of it is left. From Python:

```python
# A hand on a wall that faces +X, five seconds long (the time and the 33 °C are what you get when you do not say them).
rs.thermal.add_print("Wall", [0, 40, 130], [1, 0, 0], shape="picture", picture="/Game/Thermal/T_Hand",
                     half_size_cm=[10, 10, 3], touch_c=33, touched_s=5)
# {'id': 1, 'material': 'Drywall', 'material_from': "its mesh's only slot", 'first_share': 0.77, 'half_left_s': 4.0, ...}

# Bare footprints toward +X, a second a step: the first is the oldest. A walker's right foot is on +Y.
for i in range(8):
    rs.thermal.add_print("Floor", [40 * i, 9 if i % 2 else -9, 0], [0, 0, 1], shape="picture",
                         picture="/Game/Thermal/T_FootRight" if i % 2 else "/Game/Thermal/T_FootLeft",
                         half_size_cm=[5.5, 13, 3], touch_c=30, touched_s=0.7, ago_s=7 - i)

# A cold can stood on a table for a minute.
rs.thermal.add_print("Table", [120, 30, 74], [0, 0, 1], shape="cylinder", half_size_cm=[3.3, 3.3, 3],
                     toucher="can", touch_c=5, touched_s=60)
```

The RPC under it is `add_thermal_print`; in Blueprint and C++ it is `AddThermalPrint` of the thermal world subsystem, with a `Thermal Print` structure. `clear_prints()`
(`clear_thermal_prints`) takes prints away: all, those of one actor, or the one with a number.

A print moves the surface part of the way toward the temperature of what touched it. That part is its **share**. Five seconds of skin at 33 °C on a surface at 20 °C, as
the calculation has it (the presets' values):

| | share at first | reads | half of it left after | what it looks like |
|---|---|---|---|---|
| drywall (`Plaster`), 12.5 mm | 0.77 | 30.0 °C | 4 s | bright and sharp; a twelfth of it left after two minutes |
| wood, 20 mm | 0.75 | 29.7 °C | 4 s | as drywall |
| glass, 4 mm | 0.44 | 25.7 °C | 6 s | then slowly: a third of it is left after two minutes, the fingers run together |
| concrete | 0.41 | 25.3 °C | 5 s | faint from the start |
| steel sheet, 1 mm | 0.46 | 26.0 °C | 137 s | one warm patch within half a minute |

| Setting (RPC and Python) | What it is | Without it |
|---|---|---|
| `position`, `normal` | the point that was touched, on the surface, and the way out of the surface there | needed |
| `on` | a component, bone or socket of the actor from which the places count; the print rides on what was touched in any case | the world |
| `shape` | `box`, `cylinder` (round), `ball`, `picture`, `strip` | `box` |
| `half_size_cm` | half the size: to the right, down, and how far the surface may lie from the point. A strip reads the second as half its width | 8, 10, 5 |
| `turn_deg` | clockwise, as seen by who looks at the surface. At 0 the upper edge is toward the world's up, on a floor toward +X | 0 |
| `picture`, `picture_lay`, `layout_from`, `layout_to` | as a spot's picture ("An object in use" above): `flat`, `wrapped`, `by_texture`. Wrapped, the third half size is the pipe's radius | flat |
| `to`, `between_s` | a strip's newer end, and how much later it was touched than the older one | |
| `touch_c`, `touched_s`, `toucher` | how warm, how long, and `skin` or `can` (as much heat as the water in it) | 33, 5, `skin` |
| `ago_s` | how long ago the touch ended | 0 |
| `soft_edge` | the outer part over which it falls to nothing, a share of the smaller half size | 0.2 |
| `material` | what was touched: a type of the thermal library or a preset | found, see below |
| `first_share`, `half_left_s` | the first share and the time after which half is left, by hand in place of the calculated ones: a parked car's patch, say | calculated |

- **The material** is found from the mesh's slot under the point, by the same tags, library and label as its other thermal values; the answer says how (`material_from`). A wall that only has a
  segmentation label fades as that class's material. If nothing says what the slot is made of, the print fades as on concrete, with one Warning for each material. How thick the thing is counts too: `Thickness_mm` of the library's type, or
  `RS_Thermal=Glass,thickness=10`. The presets' thicknesses are ordinary guesses.
- **Where prints overlap** they are taken oldest first. Two hands on one place are warmer than one and never warmer than the hand; a can on a warm print makes it cold. A recipe's
  warm spots come before every print.
- **Everything runs on the thermal clock.** With the clock standing (rate 0), or with the thermal world subsystem's `bEnablePhysics` off, a print stays as it is until `advance_thermal_seconds`
  moves the clock on.
- **It shows on a surface with a fixed temperature too,** which the heat of an object in use does not.
- **The first frame has it:** the call waits until a picture is loaded. In a packaged game the picture must have been cooked: put its folder into
  `DirectoriesToAlwaysCook` unless a map uses it.
- **Limits.** 240 prints an object (216 beside a car's warm spots), and 32 that reach one place: beyond that the faintest goes, and the log says so once. Where that is the new one, or where nothing
  of a new one is left to see, the answer has `kept: false` and says why. No landscape. A touch of many minutes by something alive comes out too weak: set `first_share`. The hand itself does not
  cool down. Not known: how hard something pressed, paint, sweat. Against the one study we compared with, the times are right within a factor of about 1.5.
- **What prints cost** (one sensor of 1920 x 1080, a wall that fills the frame, on an RTX 4090): 240 hands scattered over it add 0.2 ms to a
  capture on the graphics card at its full clock, roughly 0.5 to 0.9 ms while it idles at a low one, and 0.4 ms on the game thread. 24 cost next to nothing. Many large ones on one place are dear: 32 that
  each fill the frame add 1.8 ms on the idling card.
- **Each frame's metadata** says how many prints an object has and the largest share: `heat_from_use` ("Per-frame metadata" above).

### Sub-mesh variation via `RS_ThermalTex=` actor tag

```
RS_ThermalTex=/Game/Thermal/T_HotPipe.T_HotPipe
```

Set this tag on an actor and the sensor's `RescanActor` builds a per-actor value set with `bUseThermalTexture=1` and the texture bound. The texture is a 16f single-channel — author it with raw °C values (37 for skin, 80 for engine bay, etc. — **NOT** Kelvin).

`RS_Thermal=` (numeric or preset) continues to set scalar params. Combine both tags on the same actor: `RS_Thermal=` controls ε / α_s, `RS_ThermalTex=` overrides T_surface from texture instead of from the scalar formula.

### Untagged-actor fallback

| `UntaggedFallback`     | Effect                                                              |
|------------------------|---------------------------------------------------------------------|
| `StencilClass` (def.)  | Per-class value sets built from the world's data asset; a mesh's class comes from its tags through the world (its actor's tag, else its own), never from a stencil |
| `Ambient`              | One shared value set at default scalars (ε=0.95, α_s=0.5)           |
| `Hide`                 | Untagged actors are not drawn (their pixels read as empty sky), unless the material library gives one of their slots a type |

### Per-slot thermal types: the material library

`RS_Thermal=` and `RS_ThermalTex=` describe a whole actor. To give each **material slot** of a mesh its own
thermal type (paint, glass, rubber, chrome on one car), set `Config.MaterialLibrary` on the sensor to a
`UMaterialThermalLibrary` data asset (ADR-0020, ADR-0022). Material mode only.

A library holds:
- **Types:** a named table of thermal values. Pick a `ThermalPreset` (`PaintBlack`, `PaintWhite`, `Glass`,
  `Rubber`, `Plastic`, `Wood`, `AluminumOxidized`, `SteelPolished` and the rest of `EThermalMaterialPreset`) or
  enter `Custom` values.
- **Bindings:** which slots get which type. `MaterialBindings` bind a material everywhere it appears;
  `MeshBindings` bind one mesh's slots by name or index.
- **Scan rules (editor only):** patterns over slot names or material names. **Scan & Assign** (a button on the
  asset) reads the meshes in `ScanTargetMeshes` and writes exact bindings. Patterns never run at runtime.

A slot's type is decided by the first of these that has one: the actor's `UThermalObjectComponent` `SlotOverrides`,
then the mesh binding, then the material binding, then the actor's own type (its tag, or the untagged fallback).

A library type gives a slot its material values; its temperature is a level. An untagged actor whose shape can be
measured gets its own level for each type it shows, and the rest share one level per type ("Levels" above;
ADR-0026, ADR-0027). An object that needs its own heat history (a car that has driven out of the shade) needs
`RS_ThermalDynamic=` or a `UThermalObjectComponent`, not a library type; the warmth of a car's use is a tag of its own
("An object in use: heat from use" above).

A library asset belongs to the project that uses it: copy a preset's values into your own asset rather than
pointing at another project's. A slot no rule names falls through to the actor's own type, so check
`debug_material_type` (the per-pixel type id; written with `bExportAllDebugChannels`, or an output whose
`DebugChannel` is `MaterialType`) after a scan.

### Typing a vehicle

1. Name the vehicle's materials by role (`..._Paint`, `..._Glass`, `..._Tire`, `..._Chrome`, `..._Trim`).
2. In your library, add one type per role from a preset: paint → `PaintBlack` or `PaintWhite`, glass → `Glass`,
   tires → `Rubber`, chrome → `SteelPolished`, plastic trim → `Plastic`.
3. Add a `MaterialName` scan rule per role (`Paint` → the paint type, and so on), list the vehicle meshes in
   `ScanTargetMeshes`, and press **Scan & Assign**. Every vehicle that shares those materials is typed at once; no
   component is needed on the vehicle.
4. Set the library on the thermal sensor (`Config.MaterialLibrary`), with `Config.SourceMode = Material` at attach.
5. Capture one frame and read `debug_material_type`: each part should show its type's id.

A patch on a vehicle (a board, a sheet) is its own actor with its own type. Engine decals are not drawn by the
thermal pass, and one slot holds one type, so a patch painted into the body's texture or slot is invisible to the
sensor. The vehicle reads like a car of those materials that nobody has driven for hours. Its own heat (engine, tyres,
brakes, exhaust) comes with its label once it drives, or with the tag `RS_ThermalUse=Car` ("An object in use: heat from use" above).

### Plugin assets

- **`MF_SensorSwitch`**, **`MF_ThermalSide`**, **`MF_ThermalScene`** at `/RealisticSensors/Materials/MaterialFunctions/`:
  the switch, the thermal side and the scene values a landscape's thermal look reads. Built by
  `Content/Python/thermal_scene_build.py`; do not edit by hand.
- **`RT_ThermalBranchValues`** at `/RealisticSensors/Rendering/`: the table: the values, their index and, while a sensor has
  shadow memory on, the past sun shadow maps (the layout: `Thermal/ThermalBranchTable.h`). A sensor that cannot load it, or
  finds it the wrong size, logs an Error and draws no thermal picture.
- **`RT_ThermalPictures`** at `/RealisticSensors/Rendering/`: the pictures of warm spots, 64 tiles of 256 x 256 (`Thermal/ThermalPictures.h`).
  Filled by the sensors; the same Error without it.
- **`M_ThermalPass`** at `/RealisticSensors/Materials/M_ThermalPass`: the parent of the instances that hold the value
  sets. It is not drawn.
- **`MPC_ThermalScene`** at `/RealisticSensors/Materials/MPC_ThermalScene`: the sun (`Sun_Direction_Toward`,
  `Sun_Temperature_K`, `Sun_Visibility`) and the values of the sun's depth picture.

### Texture import settings

If you author thermal textures (EXR float for sub-mesh variation), import with:

| Setting | Value |
|---|---|
| **Compression Settings** | `HDR` (TC_HDR) — preserves float precision |
| **sRGB** | OFF — data is linear °C, not color |
| **MipGenSettings** | `NoMipMaps` — exact texel-to-UV mapping |
| Texture Group | `World` (default; doesn't matter for thermal) |

Absolute-mode textures (raw °C in R) will display solid red in the Content Browser thumbnail because R values like 50.0 saturate the [0,1] color preview. The data is correct; the preview is just visualizing the wrong thing. Pattern-mode textures ([0,1] R) preview correctly as grayscale gradients.

### When to use which mode

- **Stencil mode** (default): zero scene prep beyond existing seg setup; class-level granularity is sufficient; you want maximum performance (one capture pass).
- **Material mode**: per-pixel thermal (each pixel's sun, shade and sky view, levels that keep their heat, per-slot types, textures); every surface drawn with its own shape; worth preparing the project once with the scene tool.

### Limitations vs stencil mode

| Limitation | Material mode | Stencil mode |
|---|---|---|
| Preparation | the scene tool, once per project and after new content | none beyond the labels |
| Texture-driven sub-mesh variation | ✅ via `RS_ThermalTex=` | ❌ class-level only |
| Per-class baseline | ✅ via StencilClass fallback | ✅ default |
| Warm engine, tyres, exhaust of a car in use (`RS_ThermalUse=`, or its label) | ✅ | ❌ one Warning for what is tagged |
| 256-class limit | N/A | yes |
| Stencil pool exhaustion (>240 RS_Thermal overrides) | N/A | yes |
| Capture passes per frame | 1; one more for the material-type picture, one more for the sun's depth picture | 1 |
| Custom Depth-Stencil pass required | for see-through surfaces (glass): the sensor switches custom depth on for their meshes, and a see-through pixel behind that depth is dropped; nothing else in this mode reads the pass | required |

### Known limits

- **Worlds packed by FastGeo.** A packed object has no component, so it carries no row: it is drawn by its material's
  thermal type at a shared level, or in its own look when its material has no switch. The plugin's README, "Known
  limits", says what each sensor does with packed objects and how to launch a world unpacked.
- **A shared level held from another hour, or pinned.** A shared set draws the sun pattern of the present hour
  about a level that holds another hour's share of the sun: a surface that is not flat reads too cold until the level
  has settled ("How it works", step 4). This stands for what draws on a shared level: the objects of a world packed by
  FastGeo, untagged surfaces on the ambient level, the slots of an actor with a thermal tag or component that take a
  library type or an inline override, and a landscape on a type's or a class's level. Every other actor has a level of its own ("Levels").
  On that one, when it is held from an hour without sun, the mean is right for a measured shape and near it for one
  taken for a ball; the ball's shaded side reads below the level by `α_s · SolarGain_C · 0.25`.
- **A pause at every recording start and stop in a very large world.** Each start and stop of a recording hands out
  or takes back the world's instance numbers, and the thermal rows are then worked out again in full. In a large
  unpacked city of about 37,000 components that takes about one second, each time; in a small scene it is not felt.
- **A cost with no thermal camera.** Every prepared material carries the switch in its shader, so the passes that
  shade materials do a little more work in every camera and the main view. In a large prepared city scene the
  graphics card took about 0.25 ms more per frame with no thermal camera at all, in the passes that shade materials.
- **Glass casts no shadow** in the sun's depth picture: that picture is drawn without see-through surfaces.
- **A one-sided glass sheet seen from behind** is not drawn.
- **Glass hotter than about 64 °C** can read up to about 0.06 °C high.
- **A mesh part with no material at all** is left out of the thermal picture and listed (`get_thermal_left_out`).
- **A few single pixels** in two of the plugin's test scenes differ from the picture of earlier versions by more than
  0.05 °C; why is not known.
- **One value set per landscape material**, whatever its paint: a value set per painted layer is not in this version.
- **Not meshes** (particles, splats) have no thermal value.
- **Refused by the scene tool** (above) means left out by the sensor: the slots of packed level actors,
  construction-script and distance-view (HLOD) components that draw a material the project cannot edit, and
  alpha-holdout materials.

**Shaders before the first frame (editor runs).** In an editor run a thermal sensor, like a segmentation sensor, waits
before a recording's first frame until the engine has built the shaders of every material it will draw, so frame 0 is
not drawn with the engine's default material. The wait, the switch that turns it off (`bWaitForShadersAtRecordingStart`)
and what it does not cover are in README_Segmentation.md, "Shaders before the first frame (editor runs)", and RS
ADR-0053. Material mode still declares frame 0 a warm-up frame (`warmup_frames` in `sensor_config.json`), a thermal
transient this does not change.

**The first frame after a camera move.** The first render of every thermal capture, in both modes, goes to
the engine as a camera cut, so it is not culled by the occlusion results of the previous capture: the first frame
after the sensor's host moves shows the same surfaces as the frames that follow. Before 2026-10-05 (material mode)
and 2026-10-07 (stencil mode) that frame lagged on some pixels — a surface hidden from the previous pose was not
drawn, and its pixels carried the surface behind it: in `raw`, `debug_emissivity` and every other channel made from
the thermal pass, while material mode's `debug_material_type` (the capture's second render) was already right.
Measured on one large outdoor map, 640×480, moves of 2 to 28 m: material mode up to 173 pixels, up to 21 K;
stencil mode 56 to 807 pixels against a twin sensor made to cut. Now: no differing pixel after any measured move,
bar single vegetation pixels that also differ between two settled frames. A cut also snaps what otherwise trails
the camera — primitives fading in or out across a cull distance, and the pose instanced meshes take their LOD
from — so an instanced-foliage pixel can differ from an older capture's away from any occlusion edge. Since
2026-11-23 material mode's second render, the `debug_material_type` picture, is a camera cut too, so both pictures of
a frame are made under the same conditions (ADR-0023).

## References

- FLIR Thermal Imaging Guidebook: emissivity tables and thermal camera principles
- Stefan-Boltzmann Law: broadband radiance L = εσT⁴ for LWIR band approximation
- AirSim Infrared Camera: uniform-temperature-per-class baseline that this sensor improves upon
- gz-sim `thermal_camera`: heat-signature-texture model that motivated material-mode parity
