# 0022 — Thermal binding by natural key (type as pure value; material / mesh / instance layers)

> **Status (2026-06-30):** Accepted. **Supersedes the *binding* model of ADR-0021** (the
> 3-rung precedence chain + `SourceMaterials`-on-the-type + per-type `MatchRules`). ADR-0021's
> *value-source* axis (one `FMaterialThermal` + a shared `EThermalMaterialPreset` stamp) is
> **unchanged and still in force**. Decided by the Body (Scott) via `/grill-with-docs` while
> testing the ADR-0021 scan on the real car. Reworks plan tasks T3/T4/T7 (T1/T2/T5/T6 survive).

## In plain terms

ADR-0021 put both "what a material type IS" (its thermal values) and "which surfaces ARE it"
(`SourceMaterials` + scan `MatchRules`) on the **type**. Testing the scan on the 28-slot car
exposed a category error: **`SourceMaterials` and material-name matching are *material*-keyed**
("this UE material is Chrome, everywhere"), but **slot name and slot index are *mesh*-specific**
("slot 3 of *the car*"). A slot binding cannot live in a material-keyed structure without losing
its slot-specificity — which is exactly why the scan collapsed renamed slots back to "the material
in that slot." The fix: the **type becomes pure value**, and bindings live at their **natural key**.

## Decision

**`FMaterialTypeEntry` is pure value** — `TypeName` + `Thermal` (+ the `ThermalPreset` stamp).
It owns no bindings and no scan rules. ("What Chrome IS," not "what is made of Chrome.")

**Bindings resolve in a 4-rung precedence chain (most-specific wins), per material slot:**

| Rung | Binding | Key | Home | Status |
|---|---|---|---|---|
| 1 | **Instance override** | actor instance + slot (name/index) → type \| inline | `UThermalObjectComponent.SlotOverrides` | shipped (T5–T7) |
| 2 | **Mesh binding** | mesh asset + slot (name/index) → type | `UMaterialThermalLibrary.MeshBindings` | NEW |
| 3 | **Material binding** | material asset → type | `UMaterialThermalLibrary.MaterialBindings` | refactor of `SourceMaterials` |
| 4 | **Actor default** | `RS_Seg` class → palette, or generic | existing | existing |

- **Material binding** — a flat `[{ TSoftObjectPtr<UMaterialInterface> Material, FName TypeName }]`.
  The same runtime reverse-map as before, lifted off the type. Global: "all chrome reads as Chrome."
- **Mesh binding** — `[{ TSoftObjectPtr<UObject> Mesh, TArray<FMeshSlotBinding> Slots }]`, where
  `FMeshSlotBinding { FName SlotName; int32 SlotIndex; FName TypeName }` (name = group, else index;
  reuses the `SlotKeyResolve` model from T5). One entry per mesh → **multiple mesh assets** is just
  multiple entries. Resolved against the slot's owning mesh **asset** (shared by every instance of
  that mesh), which is what distinguishes it from rung 1 (a single placed actor).

**Scan is author-time input that *produces* bindings — it does not live on the type.** A flat
`ScanRules: [{ FString Pattern; EMaterialMatchMode Mode; EMatchField Field; FName TypeName }]`
(`EMatchField ∈ { MaterialName, SlotName }`) + `ScanTargetMeshes: [mesh, …]`. Running the scan over
the target meshes writes **material bindings** (MaterialName hits) and **mesh bindings** (SlotName
hits). First matching rule wins (rule order = precedence); idempotent append; conflicts logged.
Patterns never run at runtime (ADR-0020 runtime-exact invariant intact — bindings are exact).

**Mesh-binding keys are slot name/index only** — material-name as a mesh-scoped key would just
duplicate the global material binding (rung 3).

**A scan rule may optionally scope to specific meshes** (added 2026-06-30 after the Body tested the
scan): each `FScanRule` carries `MeshFilterMode : EMeshFilterMode { Exclude (default), IncludeOnly }`
+ `MeshFilter : TArray<TSoftObjectPtr<UObject>>`. **Empty filter = applies to all** `ScanTargetMeshes`.
Non-empty: **Exclude** (default) = all target meshes *except* the listed ones; **IncludeOnly** = only
the listed ones. (The default is exclude — adding a mesh *removes* it from this rule's scan; flip to
IncludeOnly to make the list an allow-list. The boolean was replaced by this enum to remove the
naming ambiguity the Body flagged.) Keyed by mesh **asset ref, not index** (the position trap the
rest of this ADR eliminates). Handles the cross-mesh name collision ("`glass`" → AutomotiveGlass on
the car but WindowGlass on a building). A picker restricted to the `ScanTargetMeshes` set would need
a custom details customization — deferred; the plain asset-array picker suffices.

**`FScanRule.Field` defaults to `SlotName`** (the common case is authoring by the mesh's own slot
names; MaterialName is the opt-in for project-wide material identity).

## Considered options

- **Keep `SourceMaterials` + `MatchRules` on the type (ADR-0021).** Rejected: conflates the
  material-keyed and mesh-keyed domains; slot/index targeting is inexpressible without throwing away
  slot-specificity.
- **Per-mesh binding as a separate `UMeshThermalBindingAsset`.** Rejected for now: a list inside the
  library keeps the car's types + its mesh binding in one asset and still handles N meshes; promote
  to a separate asset only if bindings need to be shared across libraries.
- **Match rules stay on the type as a convenience.** Rejected: once rules target *either* material
  or slot bindings, keeping them on the (now pure-value) type re-muddies it; one flat `ScanRules`
  list is the single place to read author intent.
- **Collapse rung 1 (instance) into rung 2 (mesh).** Rejected: different scopes — mesh binding
  applies to every instance of a mesh asset; the instance override is one placed actor. Both are
  real; the mesh binding removes per-instance repetition the override would otherwise force.

## Consequences

- **Reworks the just-shipped binding code:** `FMaterialTypeEntry` loses `SourceMaterials` +
  `MatchRules`; the reverse-map builds from `MaterialBindings`; `ResolvePerSlotMID` grows the rung-2
  mesh-binding lookup; the scan writes two binding lists. **Survives unchanged:** the preset stamp
  (T1), the `FMaterialMatchRule`/matcher (T2, gains an `EMatchField`), the `SlotKeyResolve` pure fn
  (T5, now used by both rung 1 and rung 2), the inline MID pool (T6), the per-type MID pool (built
  from `Types`, which still carry `Thermal`).
- The runtime resolver gains a mesh-asset → binding precompute at capture init (O(1) per slot).
- **Deferred (named):** mesh-scoped material-name keys; a standalone mesh-binding asset; regex scan
  mode; the `debug_material_type` channel (still deferred from ADR-0021).

## Folded from ADR-0021 (2026-11-02)

ADR-0021 fixed the whole thermal-material assignment model as two axes, value source and binding. Its
binding axis is superseded above; its value-source axis is still in force, and with it the parts of its
instance override that rung 1 keeps:

- **Value source (*what* `FMaterialThermal` a thing gets).** One shared bundle (`FMaterialThermal`) and one
  shared **preset stamp** (`EThermalMaterialPreset` → `GetThermalPresetProperties`, the handbook table). The
  stamp is a starting-value picker, never the runtime truth: the `FMaterialThermal` it fills always is.
  The authored entries have the stamp helper (`ThermalPreset`): library types (`FMaterialTypeEntry`), slot
  overrides (`FThermalSlotOverride`) and palette classes (`FSemanticClassEntry`). The thermal sensor's two pool
  bundles do not: `FThermalConfig::AmbientThermal` and `FThermalConfig::LandscapeThermal` carry no `ThermalPreset`
  and take their defaults from `FThermalConfig`'s constructor. Presets are not an alternative to the library; they
  are the value source an entry with the helper stamps from.
- **Rung 1's keys and values.** An instance override is keyed by **`SlotName`** (a *group* selector: every
  slot with that name; keeping names unique is the author's job) **or `SlotIndex`** (one slot); `SlotName`
  wins when set. Its value is a library **`TypeName`** or, for a one-off not worth a library entry, an
  **inline `FMaterialThermal`** (with the stamp); `TypeName` wins when set. Slot names resolve to indices at
  capture through `UPrimitiveComponent::GetMaterialSlotNames()`. Name over index because a 28-slot mesh
  makes indices unmanageable and a reorder or re-import silently re-targets every index-keyed override;
  the index stays as the key for duplicate or automatic slot names.
- **Scan match modes.** `Substring` and `Wildcard`; regex is deferred until a consumer needs it (it adds an
  engine dependency for none today).
