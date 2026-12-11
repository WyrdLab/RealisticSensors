# 0038 — Baked per-mesh sun-exposure tables (one path in editor and packaged builds)

> **Status (2026-09-29): Accepted.** Packaged M1 (the thermal host project's step 0c-2) matches the editor under the
> owner's cross-build rule (its `tools/m1/compare_builds.py`): class medians within 0.05 K, zero-mean per-pixel differences (p99 ≤ 2.0 K),
> id flips ≤ 0.2 % in clusters ≤ 8 px. It reports 0 unmeasured meshes on M1, S07 and S14; S07 15/15 and S14 40/40 pass
> packaged. Before the bake the same comparison showed Wood +13.5 K. The remaining per-pixel landscape difference is
> separate from this ADR (a witness entry of the thermal host project).
> `<host-evidence>` stands for the thermal host project's evidence folder.

## In plain terms

A thermal surface is drawn as its solved average temperature plus a sun pattern. The pattern averages to zero over the
object only if the material is told how much of the object faces the sun on average: its **pattern mean**
(`ComputeActorSunPatternMean`: the area-weighted mean of `max(0, N·sun)` over the rendered static-mesh surface; the
contract is in `ThermalWorldSubsystem.h`).

RS already computes that from a small **direction table** per actor: at most 1,024 bins, each an area and an average
face normal. It builds the table at RUNTIME by walking every LOD0 triangle. A cooked mesh does not keep its triangles on
the CPU (no `bAllowCPUAccess`), so in a packaged build those meshes silently leave the mean.

Measured on M1 (2026-09-29, `<host-evidence>\phase0\0c_m1_pkg.log`, `score_out_pkg.txt`): day Wood 24.8 → 38.3 °C,
Stone 25.3 → 32.7 °C, Vegetation 26.0 → 29.7 °C. Night was unchanged. The only warning was the Warning-level
"LOD0 render data is not CPU-resident" log.

## Decision

1. **Bake the table per MESH ASSET, in the mesh's own (local) frame, where triangles are readable** (editor / cook).
   It is stored OUTSIDE the mesh assets, in one RS data asset per project, keyed by mesh. RS never modifies scene or
   marketplace meshes. The bake builder is the existing triangle walk, moved: it is the ONLY code that reads triangles.
2. **One runtime path in every build (editor, PIE, `-game`, packaged).** For each visible static-mesh component, and
   each instance of an instanced component:
   - take the baked bins;
   - rotate each bin normal by the current world rotation, and apply scale (normal by the inverse-transpose, area by
     the scale's effect on that normal);
   - fold the result into the actor's world table.

   The existing cache (keyed on rotation and scale) and the per-capture ≤1,024 dot products are unchanged.
3. **The editor bakes on demand.** A missing or STALE table (the mesh was edited or reimported) is rebuilt from
   triangles in memory by the same builder, so PIE and editor runs never use a stale table. A packaged build cannot
   bake: a mesh without a table is an **Error** logged once per mesh, and the count of unmeasured meshes is written into
   the frame metadata, so the data says so.
4. **Packaging bakes first.** The packaging step runs the bake over the maps it cooks and saves the table asset, so the
   cooked build carries it.
5. **Skeletal meshes are unchanged** (the isotropic 0.25, logged). A rest-pose bake is a possible later refinement.

## Why

- **The mean is required.** A constant 0.25 was the ~13 °C plate defect and the +3.8 °C pond. Computing
  it per pixel on the GPU would need a per-object reduction pass. Solving per orientation would be a physics change
  while physics is frozen.
- **One path, because two paths is how this divergence happened.** Editor tests would otherwise exercise a path that
  packaged builds never run.
- **Cost:**
  - the table is ≤1,024 × 16 bytes per mesh, a few KB typically, well under 1 MB for M1;
  - a rotating object or a large instanced scene folds ≤1,024 bins per transform instead of re-walking every
    triangle (M1 once measured ~130 ms for a 2.87 M-triangle rebuild);
  - a MOVED object is unaffected, since the mean is over normals only.
- **Kept outside the mesh assets** so partner and marketplace content (e.g. the downstream renderer's) is never re-saved.

## Consequences

- **Rotation and uniform scale are exact** up to the existing binning (Jensen) bias. **Non-uniform scale is an
  approximation**, because bins average several faces. A parity test (baked-and-transformed vs. a direct triangle
  build of the transformed mesh, on engine shapes and M1 meshes) MEASURES the error and sets the tolerance. If the
  error is unacceptable, non-uniform scale falls back to baking per scale in the editor and fails loudly when packaged.

  **Measured (2026-09-29), |pattern-mean error| baked-and-folded vs. direct, max over 5 suns (incl. one below the
  horizon):**

  | Mesh set | Rotation / uniform scale / mirror | Non-uniform scale | Total-area error (non-uniform) |
  |---|---|---|---|
  | Engine Cube, Plane (flat) | 6e-8 | 6e-8 | 0 |
  | Engine Sphere, Cone, Cylinder (curved) | ≤ 5.2e-5 (sphere) | ≤ 1.8e-4 (sphere, mirror (−1,2,0.5)) | ≤ 1.2e-4 relative |
  | All 41 baked M1 + S12 meshes (`-run=RsBakeMeshSunTables -Parity`) | ≤ 5.1e-4 (`SM_Cliff_C`) | ≤ 8.8e-4 (`SM_BigCliff_D`) | — |
  | All 45 meshes the packaging map list bakes (20 maps, `-Prune -Parity`) | ≤ 5.1e-4 | ≤ 8.8e-4; 0 meshes > 1e-3 | — |

  Before generated meshes were excluded (below), two kinds exceeded 1e-3: S07's landscape `LandscapeNaniteMesh_0`
  (1.5e-3 under the synthetic (2, 1, 0.5) scale) and M_Default's `StaticMesh_HLOD0_Instancing_0` meshes (up to
  3.6e-3). Both are GENERATED meshes and are now never baked or folded, so no table carries them. The mesh rows use
  scales (1.3, 0.8, 1.1), (2, 1, 0.5) and (1, 1, 3) with three suns.

  The fold is exact per bin under rotation, uniform scale and mirroring (`FoldTransformed`: `w = s_d·cof(S)·n` with
  `s_d` the builder's determinant sign — `|det S|·S⁻¹n` for a non-singular S, and still the builder's answer at a zero
  scale axis — `n' = R·w/|w|`, `a' = a·|w|`); what remains is REBINNING — a baked bin's mean direction lands in one world bin where
  its triangles might have split across two, moving the Jensen bias. Under non-uniform scale the direction also
  stays exact (the area-weighted vector sum maps linearly); only a multi-direction bin's scalar area is approximated.
  The engine-shape test (`RealisticSensors.Thermal.MeshSunTableParity`) fences every class at **1e-3**; no mesh
  measured exceeds it, so the per-scale fallback above is not needed (a pattern-mean error δ renders as
  `α_s·SolarGain_C·δ` away from the level). The fold costs **~26 ns per bin** (measured, 1.7 M folds), so the ISM budget
  is 4 M bin folds per component (~0.1 s, once per pose change).
- **Per-capture cost (measured on M1, `rs.Thermal.ProbePatternMeanCost 5`, editor-binary `-game`, 2026-09-29):** 164
  static-mesh actors; building every table 863 ms once; the cached pass (the per-capture steady state for all of them)
  9.0 ms median. The ISM SIGNATURE walk (every call) is capped separately at 2,048 hashed instances per component:
  3.3 ms per full pass over M1's 33 foliage components (29.5 k instances), against 10.6 ms (95 k) uncapped at the
  fold stride and 5.6 ms (50.6 k) at the pre-ADR-0038 triangle-budget stride. **The FOLD samples more foliage than
  r11 did:** the bin budget gives strides 1–2 where the triangle budget gave 2–9 (components 2, 18–20, 27, 29–34), so
  M1 foliage means are over more instances than in r11 — a sampling change to expect when comparing against r11.
- **Staleness needs a key tied to the mesh's geometry**, such that an edited mesh rebakes. **Chosen:** a 64-bit hash
  of the mesh's render-data DERIVED-DATA KEY (`FStaticMeshRenderData::DerivedDataKey`, editor-only). It is the
  engine's own identity for the render data built from this source geometry with these build settings — it embeds the
  source mesh description's content hash, so a reimport or edit moves it — and it needs no triangle read to validate a
  table. It also moves on build-setting or engine DDC-version changes that leave the triangles alone: those rebake
  needlessly, the conservative direction. An editor build RECOMPUTES the key at every lookup, cache hits included (a
  pointer compare of the render data could be fooled by address reuse after a rebuild; the key cannot). Measured
  stable across processes (a second commandlet bake: 41 fresh, 0 built, asset byte-identical; the editor automation
  run reads the commandlet's tables as fresh). A packaged build has no key: every build ALSO compares a FINGERPRINT
  stored at bake — LOD0 index count, vertex count and render-data bounds, all of which survive the cook's CPU-copy
  discard — so a cooked mesh changed after the bake reads STALE (Error, counted, excluded) instead of folding the old
  table. A live count of 0 (a LOD0 the cook stripped) is not compared; the bounds still are.
- **The frame metadata gains an unmeasured-mesh count:** `thermal_stats.pattern_mean_unmeasured_meshes` — distinct
  static-mesh assets excluded from a PatternMean so far in the world (monotone; 0 is the only healthy value).
- **Generated meshes are excluded by design, in every build** (decided by the main Claude session within the owner's go-ahead to proceed, 2026-09-29; reported to the owner): a mesh that is not
  its package's main asset — outer not a package (a landscape's Nanite mesh), an object of an `__ExternalActors__` /
  `__ExternalObjects__` package (M_Default's HLOD instancing meshes), or named unlike its package — is never baked and
  never folded, logged once per mesh per world at Log ("not measurable by design"), and NOT counted as unmeasured.
  Such a mesh has no path a cooked build is guaranteed to keep, so identical editor/packaged behaviour beats partial
  coverage. A mesh created at runtime (transient package) is not "generated": the editor measures it in memory, a
  packaged build reports it unmeasured.
- **As built:** the builder, the fold and the resolver are `RS::Thermal::MeshSun` (`Thermal/MeshSunTable.h`); the
  library asset is `URsMeshSunTableLibrary` at `UThermalWorldSubsystem::MeshSunTableLibrary` (Config=Game, default
  `/Game/RealisticSensors/RS_MeshSunTables`; the project must list its directory in `DirectoriesToAlwaysCook`); the
  bake is `rs.Thermal.BakeMeshSunTables [maps]` in the editor (refused with no maps in a PIE world, whose levels are
  duplicates) and `-run=RsBakeMeshSunTables -Maps=A+B [-Prune] [-Parity]` headless. `-Prune` (package.sh passes
  it) removes every entry the bake did not collect, so the cooked library is exactly the cooked maps' meshes; any bake
  drops generated-mesh entries and the old table of a mesh whose rebuild FAILED (the bake then fails). As of
  2026-09-29 the packaging bake holds 45 tables (370,416 bytes), 66 generated meshes excluded. The bake collects every static-mesh component's mesh in the maps (persistent level, OFPA external actors,
  streaming sublevels; hidden components too — one can be shown at runtime) plus the engine basic shapes the stage
  scripts spawn by path; a World Partition map (M_Default) has all its on-disk actor packages loaded first, since the
  level load skips them. Landscape grass is not collected:
  the CPU walk sees its instanced components with zero instances, so they are never folded.
- **Deformed meshes stay unmeasured,** as today: spline meshes are measured undeformed (an idea of the thermal host project), skeletal
  meshes are not measured.

## Extra assets: meshes that only spawned actors use (2026-10-04)

The bake above collects from MAPS, so it covers the meshes PLACED in them (plus the five engine basic shapes). A mesh
that only a runtime-SPAWNED actor uses — a vehicle Blueprint, a prop spawned by path — is in no map. It got no table, so
a packaged build logged it as an Error and counted it in `thermal_stats.pattern_mean_unmeasured_meshes` on every frame.

**The bake now also takes a list of extra assets.** Each entry is one of:

1. **a static mesh asset** (`/Game/Props/SM_Tower`) — that mesh;
2. **a Blueprint asset** (`/Game/Drone/BP_Iris`, with or without `_C`) — every static mesh its components reference:
   for the generated class and every Blueprint parent class up the chain, each construction-script
   (`SimpleConstructionScript`) node's component template, each template of a component a construction script ADDS
   (an AddComponent node's: `UBlueprintGeneratedClass::ComponentTemplates`) and each inherited-component override
   (`InheritableComponentHandler`); the class default object's native default sub-objects; and, through a
   `UChildActorComponent`, the child actor's class (walked the same way; a cycle ends) and its template. Any
   `UStaticMeshComponent` subclass counts, instanced ones included. `/Game/X/Name_C` is read as `/Game/X/Name` only
   when that is a Blueprint: a mesh entry with a stray `_C` is an error, never the other mesh;
3. **a content folder, ending in `/`** (`/Game/Vehicles/`) — every `UStaticMesh` asset under it, recursively (asset
   registry).

- **The Blueprint walk reads component TEMPLATES only.** A mesh that a construction script or runtime code ASSIGNS
  (`SetStaticMesh`, a component created at runtime) is not seen. Name that mesh, or its folder, as its own entry.
- **An entry that names no mesh fails the bake** (an Error line, exit code 1): a path that is none of the three, a
  folder with no static mesh under it (or with a mesh that does not load), a Blueprint with no compiled class, a
  Blueprint in which the walk finds none. A silently empty entry is the failure this list closes.
- **A failed entry, or a map that does not load, costs no table.** A collection error stops the bake before the
  library is touched: nothing is built, pruned or saved, and the asset on disk is as it was. (Going on would prune,
  and save without, every table only the failed entry accounted for — and a packaging script that stops on the exit
  code would leave that rewritten library behind.) This is for collection errors only: a mesh the BUILDER cannot read
  still fails the bake after dropping that mesh's old table, as before.
- **`-Prune` keeps them.** Extra assets' meshes go into the same collected set as the maps' meshes, so a pruning bake
  keeps exactly the maps' meshes plus the extra assets' meshes (plus the basic shapes). Generated sub-object meshes are
  excluded as before.
- **Interface:** `FBakeOptions::ExtraAssets`; one entry is resolved by `CollectStaticMeshesFromAsset`
  (`Thermal/MeshSunTable.h`). Headless: `-run=RsBakeMeshSunTables [-Maps=A+B] [-Assets=/Game/Props/SM_Tower+/Game/Drone/BP_Iris+/Game/Vehicles/]`
  — at least one of `-Maps` / `-Assets`; `-Assets` alone is a valid bake; each is given ONCE (a second `-Maps=` or
  `-Assets=` is an error — the engine's switch parser would keep one and the other's tables would be pruned). In the
  editor: `rs.Thermal.BakeMeshSunTables [map ...] [Assets=<path>+<path>...]`. The parsing is
  `ParseBakeCommandletParams` / `ParseBakeConsoleArgs`. The summary line states how many meshes the extra assets
  named and how many of those no map places.
- **A named mesh is cooked because it is named.** The library asset is always cooked (the project lists its folder in
  `DirectoriesToAlwaysCook`) and holds a soft pointer to each table's mesh; the cooker follows soft references, so the
  mesh, its materials and their textures go into the package. Measured in one consumer (the thermal host project, 2026-10-04): a
  mesh in no always-cook folder and referenced by nothing cooked was absent from one package and present, with its
  two materials, in the next, whose only difference was that the bake named it. So an entry costs package size, a
  folder entry cooks every mesh under it, and the same holds for every map-collected mesh already in the library.
- **Not covered:** a mesh built at runtime (transient package) still has no table in a packaged build; a Blueprint's
  SKELETAL meshes are unmeasured as before (decision 5).
- **Tests:** `RealisticSensors.Thermal.MeshSunTableExtraAssets` (each form, each leg of the Blueprint walk, each
  error), `…ExtraAssetsChildActors` (a child-actor chain, a cycle), `…BakeExtraAssets` (a mesh only a Blueprint names
  gets a table and survives `-Prune`; the same prune without the list removes it; a collection error leaves the
  library's tables and the file's bytes as they were) and `…BakeArguments` (the argument parsing).
