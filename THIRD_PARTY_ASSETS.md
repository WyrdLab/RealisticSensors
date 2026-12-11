# Third-party assets

RealisticSensors ships no content made by other people. It ships textures of its own baked on another person's model
(see "Derived content" below). The testbed (RealisticSensorsTestbed) holds the third-party content RS used to carry,
a car and a rock, beside the Kenney characters, and the Blender texture library with its drone texture, and credits
them in its own `THIRD_PARTY_ASSETS.md`.

## Derived content

Thermal textures RS bakes itself (with the Blender tools, now the testbed's `tools/blender_tools/`) on a model someone
else made. The texture is RS's; the model's shape and UV layout, and for one texture its skin colours, come from
the model.

### The body textures

- **Files:** `Content/Textures/Thermal/Body/T_SimpleBody_Clothed.uasset` and `T_SimpleBody_Unclothed.uasset`; their
  EXR sources (with `.json`, `.png` and `_preview.png`) in the testbed's `tools/blender_tools/library/body/`.
- **Made from:** Kenney "Animated Characters Retro" (https://kenney.nl/assets/animated-characters-retro). Both are
  baked on its `Model/characterMedium.fbx`; the Clothed one is also split into skin and clothing from its
  `Skins/humanMaleA.png` (the testbed's `tools/blender_tools/configs/body_simple.toml`, the `mesh` and `diffuse` lines;
  `mesh_source` in `library/body/T_SimpleBody_*.json`).
- **Licence of the source:** CC0. The asset page shows "License", and under it "Creative Commons CC0"; checked
  2026-11-02. The testbed's `THIRD_PARTY_ASSETS.md` credits the same pack.
