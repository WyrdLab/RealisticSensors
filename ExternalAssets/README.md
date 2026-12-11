# RealisticSensors — ExternalAssets

Python tooling that sits alongside the C++ plugin.

- **`render_api/`** — launches Unreal Engine and builds/renders Level Sequences
  from JSON configs (plain `python run_workflow.py <config>`; needs a UE install).
  See [render_api/README.md](./render_api/README.md).
- **Sensor analysis + fusion** — moved to the standalone **RealisticSensorsForge**
  repo: per-sensor analysis lanes, a run-all orchestrator, a grid-video compositor, cross-
  sensor fusion, splat/3DGS export, and timestamp/HDF5 tools. It consumes captures
  via the fixed capture-input contract and does not depend on this plugin's code —
  clone it separately and use its `rsforge` CLI.

Other docs (`docs/README_*.md`) describe individual sensors; `rs_client/` is auxiliary.
The thermal-texture library and its Blender bake tools live in the testbed
(RealisticSensorsTestbed, `tools/blender_tools/`).

## Example: MultiCamera, end to end

```shell
# 1) Render the sequence (Unreal). The MultiCamera map and its config are the testbed's
#    (RealisticSensorsTestbed). From the plugin root, in the testbed:
cd ExternalAssets/render_api
python run_workflow.py ../../../../stages/render_api_configs/render_config_MultiCamera.json

# 2) Analyze the capture — in the RealisticSensorsForge repo (rsforge CLI).
#    run-all discovers sensors by structure, so point it at the SESSION ROOT;
#    it finds all actors and namespaces output per actor.
uv run rsforge run-all <path>/Saved/RealisticSensors/MultiCamera -o <out>/MultiCamera

# 3) Composite a side-by-side grid video.
uv run rsforge grid-video <grid_config.json> --sync
```
