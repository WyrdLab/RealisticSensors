// MeshSunTable.h — baked per-MESH sun-exposure tables (ADR-0038).
//
// `UThermalWorldSubsystem::ComputeActorSunPatternMean` needs, per actor, the area-weighted
// distribution of its rendered face normals. Before ADR-0038 it walked every LOD0 triangle at
// RUNTIME, which a cooked mesh cannot do (no CPU copy without bAllowCPUAccess), so a packaged
// build silently dropped those meshes out of the mean (M1 day, 4-13 °C warmer).
//
// Now:
//   * The table is baked per mesh ASSET, in the mesh's LOCAL frame, by `BuildFromTriangles` —
//     THE ONLY code in RS that reads triangles, and editor-only (it does not exist in a game
//     build, so no runtime path can reach triangles).
//   * The baked tables live in ONE project data asset, `URsMeshSunTableLibrary` (path:
//     `UThermalWorldSubsystem::MeshSunTableLibrary`, a Config=Game setting). Mesh assets are
//     never modified.
//   * EVERY build (editor, PIE, -game, packaged) reads them through `Resolve` and folds each
//     component's (or ISM instance's) table under its world transform (`FoldTransformed`).
//   * An editor build bakes a MISSING or STALE table in memory on demand (never saved there).
//     A packaged build cannot bake: a mesh with no table is excluded, and the subsystem logs an
//     Error once per mesh and counts it into frame metadata.
#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Thermal/MeshBoxes.h"
#include "MeshSunTable.generated.h"

class UStaticMesh;
class UWorld;

/** One mesh's baked sun-exposure table, in the mesh's LOCAL frame (ADR-0038 decision 1).
 *  Occupied octahedral bins only (<= 1024): each the AREA-WEIGHTED MEAN unit normal of the LOD0
 *  triangles that landed in it, and their summed area (cm^2, unscaled mesh units). */
USTRUCT()
struct REALISTICSENSORS_API FRsMeshSunTable
{
    GENERATED_BODY()

    /** The mesh this table was baked from. Soft: the library must not hard-load every mesh. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    TSoftObjectPtr<UStaticMesh> Mesh;

    /** One unit normal per occupied octahedral bin: the area-weighted mean normal of the LOD0
     *  triangles that landed in it, in the mesh's local frame. BinAreas holds the matching areas. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    TArray<FVector3f> BinNormals;

    /** cm^2 in the mesh's local (unscaled) frame, one per `BinNormals` entry. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    TArray<float> BinAreas;

    /** The sum of BinAreas (the LOD0 area the kept bins hold), cm^2 in the mesh's local (unscaled)
     *  frame. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    float TotalArea = 0.0f;

    /** Staleness key: a 64-bit hash of the mesh's running-platform render-data DERIVED-DATA KEY
     *  at bake time (`ComputeGeometryKey`). An editor build recomputes it from the live mesh at
     *  EVERY lookup and rebakes in memory on a mismatch. A packaged build has no key to compare;
     *  it checks the fingerprint below. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    uint64 GeometryKey = 0;

    /** Staleness FINGERPRINT, compared in EVERY build (a packaged one included): LOD0's index and
     *  vertex counts and the render data's local bounds at bake. All three survive the cook's
     *  CPU-copy discard (the counts are cached on the buffers; the bounds are serialised render
     *  data), so a cooked mesh whose geometry changed after the bake reads STALE rather than
     *  folding the wrong table. A live count of 0 (a cooked-out LOD0) is not compared. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    int32 Lod0NumIndices = 0;

    /** LOD0's vertex count at bake, part of the staleness fingerprint (see Lod0NumIndices). A live
     *  count of 0 is not compared. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    int32 Lod0NumVertices = 0;

    /** The render data's local bounds origin at bake, cm, part of the staleness fingerprint: it must
     *  match the live mesh's to within 1e-4 cm plus 1e-5 of the mesh's largest extent. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    FVector3f BoundsOrigin = FVector3f::ZeroVector;

    /** The render data's local bounds half-size at bake, cm, part of the staleness fingerprint, with
     *  the same tolerance as BoundsOrigin. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    FVector3f BoundsExtent = FVector3f::ZeroVector;

    /** LOD0 triangles the bake folded — provenance only. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    int32 NumTriangles = 0;

    /** The mesh as a few boxes, the one round all of it first (Mirror::FitBoxes), for the surfaces that mirror it. A second
     *  reading of the same triangles, kept here because a packaged game cannot read them. Empty in a table of an older bake,
     *  which the next bake fills. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Table")
    TArray<FRsMeshBox> Boxes;
};

/** The project's ONE store of baked mesh sun-exposure tables (ADR-0038 decision 2). Written only
 *  by the bake (`rs.Thermal.BakeMeshSunTables` / the `RsBakeMeshSunTables` commandlet), read by
 *  every build. Entries are sorted by mesh path so a rebake diffs cleanly. The bake collects from
 *  MAPS and from named EXTRA ASSETS (`FBakeOptions::ExtraAssets`): a mesh only a runtime-spawned
 *  actor uses is in no map, so it has a table only when the bake was told about it. */
UCLASS(BlueprintType)
class REALISTICSENSORS_API URsMeshSunTableLibrary : public UDataAsset
{
    GENERATED_BODY()

public:
    /** Every baked table, one per mesh, sorted by mesh path. Written only by the bake; edit nothing
     *  here by hand. */
    UPROPERTY(VisibleAnywhere, Category = "Mesh Sun Tables")
    TArray<FRsMeshSunTable> Tables;
};

namespace RS::Thermal::MeshSun
{
    /** Octahedral bin grid edge: 32x32 = 1024 bins, ~3 deg of solid angle each. Raising it buys
     *  nothing: bins hold the AREA-WEIGHTED MEAN direction of what landed in them, so a flat face
     *  is exact at any N. */
    constexpr int32 BinsPerAxis = 32;
    constexpr int32 NumBins     = BinsPerAxis * BinsPerAxis;

    /** Unit normal -> its octahedral bin index in [0, NumBins).
     *  @param N  The normal. Only its direction matters (the map divides by its L1 length); a
     *            zero vector lands in the centre bin, index 528.
     *  @return The bin index, in [0, NumBins). */
    REALISTICSENSORS_API int32 OctBinIndex(const FVector3f& N);

    /** The fixed 1024-bin accumulator both the bake (per triangle) and the runtime fold (per
     *  transformed bin) write into, and its compaction to the occupied bins. */
    struct REALISTICSENSORS_API FBinAccumulator
    {
        FBinAccumulator();
        /** `UnitN` must be unit length; `Area` >= 0. Neither is checked.
         *  @param UnitN  The face normal; a non-unit one is binned by its direction but weights
         *                the bin's direction sum by its length.
         *  @param Area   The face area, added to the bin's area; a negative one subtracts. */
        void Add(const FVector3f& UnitN, float Area);
        /** Occupied bins, each its area-weighted mean direction renormalised (NOT the cell
         *  centre), in bin order. A bin whose normals cancelled is dropped.
         *  @param OutNormals    Reset, then one unit direction per kept bin.
         *  @param OutAreas      Reset, then each kept bin's summed area, in the units it was
         *                       added in.
         *  @param OutTotalArea  The sum of OutAreas. A bin with area <= 0, or whose direction sum
         *                       is no longer than 1e-4 of its area (cancelled), is dropped from
         *                       all three. */
        void Compact(TArray<FVector3f>& OutNormals, TArray<float>& OutAreas, float& OutTotalArea) const;
    private:
        TArray<FVector3f> AccumN;
        TArray<float>     AccumA;
    };

    /**
     * Fold one LOCAL table into `Acc` as it renders under world transform `Xf` (ADR-0038
     * decision 2). With M = R*S (FTransform: scale, then rotation), each bin (n, a) becomes
     *     w  = |det S| * S^-1 * n      (the cofactor of S applied to n; sign-exact under mirroring)
     *     n' = R * w / |w|,   a' = a * |w|
     * which is `normalize(M^-T n)` and `a * |det M| * |M^-T n|` — EXACT per face. A MIRRORED
     * transform needs no separate sign: the bake's outward normal maps to the outward normal
     * (the same answer the old per-triangle walk got by negating its reversed-winding cross).
     *
     * Per BIN it is exact for rotation, uniform scale and mirroring. Under NON-UNIFORM scale the
     * DIRECTION stays exact (the area-weighted vector sum transforms linearly), but the scalar
     * area of a bin that averaged several directions is approximated by its mean direction's
     * stretch — measured by RealisticSensors.Thermal.MeshSunTableParity (ADR-0038 Consequences).
     *
     * @param Local  The mesh's LOCAL table; its first min(BinNormals, BinAreas) bins are folded.
     * @param Xf     The component's (or instance's) world transform; only its rotation and scale
     *               are used. A bin whose faces the scale flattens to nothing is skipped, and a
     *               scale with two zero axes adds nothing.
     * @param Acc    Receives one Add per folded bin: the world-frame direction and the area under
     *               the scale (cm^2).
     */
    REALISTICSENSORS_API void FoldTransformed(const FRsMeshSunTable& Local, const FTransform& Xf,
                                              FBinAccumulator& Acc);

    /** Area-weighted mean of saturate(dot(N, SunDirToward)) over a compacted table; 0 when empty.
     *  @param Normals       The table's bin directions (unit).
     *  @param Areas         The bins' areas, one per normal; the first min(Normals, Areas) bins
     *                       are read.
     *  @param TotalArea     The divisor, normally the sum of Areas (Compact's OutTotalArea).
     *  @param SunDirToward  The direction toward the sun; normalised here, and a zero vector
     *                       gives 0.
     *  @return Sum of Area * max(0, dot(Normal, Sun)) over the bins, divided by TotalArea (in
     *          [0, 1] when TotalArea is the areas' sum); 0 when TotalArea <= 0. */
    REALISTICSENSORS_API double MeanOver(const TArray<FVector3f>& Normals, const TArray<float>& Areas,
                                         float TotalArea, const FVector& SunDirToward);

    /** Where a resolved table came from. */
    enum class ESource : uint8
    {
        Library,        // the project library; its fingerprint (and, editor, key) matches the live mesh
        BakedInMemory,  // editor only: missing or stale in the library, built from triangles now
        Missing,        // no usable table and no way to build one (packaged, or the test hook)
        BuildFailed,    // editor only: the builder could not read the mesh (Detail says why)
        ExcludedByDesign, // a GENERATED sub-object mesh (IsGeneratedSubObjectMesh): never measured
    };

    /**
     * ADR-0038 (owner decision via the main session, 2026-09-29): a GENERATED mesh — one that is not
     * its package's main asset: outer not a package (a landscape's Nanite mesh), or an object in an
     * `__ExternalActors__` / `__ExternalObjects__` package (M_Default's StaticMesh_HLOD0_Instancing_0
     * meshes), or named unlike its package — is EXCLUDED from the bake and from the runtime fold in
     * EVERY build. A mesh in the TRANSIENT package (created at runtime) is not generated content: an
     * editor measures it in memory, a packaged build reports it unmeasured. Such a mesh has no stable asset path a cooked build is
     * guaranteed to keep (World Partition moves actors into generated cell packages), so the only
     * behaviour an editor and a packaged build can share is "not measured". Logged once per mesh
     * per world at Log ("not measurable by design"); NOT an Error and NOT counted as unmeasured.
     *
     * @param Mesh  The mesh; null gives false.
     * @return true when the mesh's outer is not a package, or its package path contains
     *         `/__ExternalActors__/` or `/__ExternalObjects__/`, or its name differs from its
     *         package's short name (compared ignoring case); false for the transient package and
     *         for a package's main asset.
     */
    REALISTICSENSORS_API bool IsGeneratedSubObjectMesh(const UStaticMesh* Mesh);

    struct FResolved
    {
        TSharedPtr<const FRsMeshSunTable> Table;   // null for Missing / BuildFailed
        ESource Source = ESource::Missing;
        /** Why there is no table (Missing / BuildFailed), for the caller's once-per-mesh log. */
        FString Detail;
    };

    /**
     * THE lookup every build uses. Cached process-wide per mesh object. A library table is used
     * only when it is FRESH: its LOD0/bounds fingerprint matches the live mesh (every build) and,
     * in an editor build, its geometry key matches the key recomputed from the live mesh. An editor
     * build recomputes that key on EVERY lookup, cache hits included (a CityHash of a short string),
     * so an edited or reimported mesh is re-resolved without restarting. Game thread only.
     *
     * @param Mesh  The mesh to look up; null gives Missing with Detail "no mesh".
     * @return Library with the library's table when it is fresh; else, in an editor build with
     *         in-memory baking on, BakedInMemory with a table built from triangles now, or
     *         BuildFailed (no table, Detail says why); else Missing (no table, Detail says
     *         whether the table was absent or stale). ExcludedByDesign (no table) for a generated
     *         sub-object (IsGeneratedSubObjectMesh). Every answer but the null and excluded ones
     *         is cached for the mesh object.
     */
    REALISTICSENSORS_API FResolved Resolve(const UStaticMesh* Mesh);

    /**
     * A mesh as a few boxes: the library's when its table is fresh and has them; else, in an editor build, from the triangles now;
     * else from the mesh's simple collision shapes; else its bounds. A generated sub-object (IsGeneratedSubObjectMesh) never has a
     * table, so in every build it goes by its collision shapes or its bounds. Cached per mesh object. Game thread only.
     * @param Mesh  The mesh; null gives null.
     * @return The boxes, the one round all of it first, then its parts (one at least); null for a mesh without bounds. Boxes that
     *         are not from triangles have no SlotAreas.
     */
    REALISTICSENSORS_API TSharedPtr<const TArray<FRsMeshBox>> ResolveBoxes(const UStaticMesh* Mesh);

    /** ResolveBoxes for many meshes at once, so that those worked out from triangles are worked out on all threads; the call
     *  returns when they are done.
     *  @param Meshes  The meshes. */
    REALISTICSENSORS_API void PrepareBoxes(TConstArrayView<const UStaticMesh*> Meshes);

    /** The configured library asset (`UThermalWorldSubsystem::MeshSunTableLibrary`).
     *  @return The subsystem class default's MeshSunTableLibrary path; null when it is not set. */
    REALISTICSENSORS_API FSoftObjectPath GetConfiguredLibraryPath();

    /** Drop every cached resolution and the loaded library copy (the bake calls this after it
     *  saves, and each test hook below calls it). */
    REALISTICSENSORS_API void ResetResolveCache();

    /** A number moved by every ResetResolveCache (the bake after it saves, the test hooks). Between two resets Resolve
     *  answers a mesh from its cache entry, which is written again only when the mesh's render data key moved, so
     *  while this number, the mesh's outer chain and (in an editor build) its render data key hold, Resolve gives the
     *  answer it gave. A caller that keeps a copy of an answer (UThermalWorldSubsystem::ComputeActorSunPatternMean)
     *  keeps it only that long.
     *  @return The resolver's generation; it starts at 1 and wraps. */
    REALISTICSENSORS_API uint32 GetResolveGeneration();

    /** Editor on-demand bakes since process start (a test fence).
     *  @return How many in-memory builds succeeded (BakedInMemory results); ResetResolveCache does
     *          not reset it. Always 0 in a packaged build. */
    REALISTICSENSORS_API int32 GetInMemoryBakeCount();

    /** TEST HOOK: false makes an editor build behave as a packaged one — no in-memory bake, so a
     *  missing or stale table is `Missing`. Resets the cache.
     *  @param bEnabled  Whether an editor build may bake in memory (the default is true). A
     *                   packaged build never bakes, whatever this says. */
    REALISTICSENSORS_API void SetInMemoryBakeEnabledForTest(bool bEnabled);

    /** TEST HOOK: read this library instead of the configured asset (nullptr = the configured
     *  one again). Its tables are copied at the next resolve, so it need only live until then.
     *  Resets the cache.
     *  @param Library  The library to read, held by a weak pointer; nullptr returns to the
     *                  configured one. One destroyed before the next resolve reads as no
     *                  library. */
    REALISTICSENSORS_API void SetLibraryOverrideForTest(const URsMeshSunTableLibrary* Library);

#if WITH_EDITOR
    /** The staleness key (see `FRsMeshSunTable::GeometryKey`); 0 when the mesh has no render data
     *  or no derived-data key. 0 never counts as fresh.
     *  @param Mesh  The mesh; null gives 0.
     *  @return CityHash64 of the UTF-8 render-data derived-data key, with a hash of 0 returned as
     *          1; 0 when there is no key. */
    REALISTICSENSORS_API uint64 ComputeGeometryKey(const UStaticMesh* Mesh);

    /**
     * THE triangle walk (ADR-0038 decision 1); BuildBoxes takes the same one, and no other code in RS reads mesh triangles.
     * Folds `Mesh`'s LOD0 FACE normals, taken through `Xf`, into a table: the bake passes the
     * identity (a LOCAL table); the parity test passes a world transform to get the direct
     * reference. Face normals, not vertex normals; UE's outward winding; a negative-determinant
     * `Xf` negates the cross product so the normal stays outward. Returns false (and why) when
     * LOD0 is absent or not CPU-readable. Fills `GeometryKey` and `Mesh` too.
     *
     * @param Mesh       The mesh; null fails with "no mesh".
     * @param Xf         The transform the triangles are taken through (identity for a LOCAL table).
     * @param Out        Reset, then filled: Mesh, GeometryKey and the LOD0/bounds fingerprint
     *                   (also on a LOD0 failure), and on success the bins, areas (cm^2 in Xf's
     *                   frame) and NumTriangles. A triangle with an out-of-range index or a zero
     *                   area is skipped.
     * @param OutWhyNot  When not null, receives the reason on failure; untouched on success.
     * @return false when Mesh is null, has no LOD0 render data, or LOD0 is not CPU-readable (no
     *         indices or index data, no vertices, or CPU access off); true otherwise.
     */
    REALISTICSENSORS_API bool BuildFromTriangles(const UStaticMesh* Mesh, const FTransform& Xf,
                                                 FRsMeshSunTable& Out, FString* OutWhyNot = nullptr);

    /** A mesh as a few boxes, from its LOD0 triangles (Mirror::FitBoxes). Reads the mesh and writes nothing of it.
     *  @param Mesh       The mesh.
     *  @param Out        The boxes; empty on failure.
     *  @param OutWhyNot  When not null, receives the reason on failure.
     *  @return false when the triangles cannot be read (as BuildFromTriangles) or there are none. */
    REALISTICSENSORS_API bool BuildBoxes(const UStaticMesh* Mesh, TArray<FRsMeshBox>& Out, FString* OutWhyNot = nullptr);

    /** The editor's freshness rule — the one `Resolve` applies: the table's fingerprint matches the
     *  live mesh AND its geometry key equals the recomputed one (0 is never fresh). The bake uses
     *  it too, so "fresh at bake" and "fresh at lookup" cannot disagree.
     *  @param Table        The stored table.
     *  @param Mesh         The live mesh; null (no render data) is never fresh.
     *  @param OutWhyStale  When not null, receives the reason when stale; untouched when fresh.
     *  @return true when LOD0's index and vertex counts (each compared only when live is
     *          non-zero) and the bounds match within a float tolerance, and the table's geometry
     *          key equals ComputeGeometryKey(Mesh), which must be non-zero. */
    REALISTICSENSORS_API bool IsTableFreshForMesh(const FRsMeshSunTable& Table, const UStaticMesh* Mesh,
                                                  FString* OutWhyStale = nullptr);

    struct FBakeReport
    {
        int32 MeshesSeen = 0;
        int32 Fresh = 0;       // already in the library with a matching key
        int32 Built = 0;       // added or replaced
        TArray<FString> Failed;   // "<mesh path>: <why>"
        /** COLLECTION problems: a map or actor package that did not load; an extra asset that named
         *  no mesh. Any one stops the bake before the library is touched (BakeMapsAndSave). */
        TArray<FString> Errors;
        TArray<TWeakObjectPtr<UStaticMesh>> Meshes;   // every mesh baked (collected, not excluded), path-sorted
        int32 ExcludedGenerated = 0;   // collected meshes skipped as generated sub-objects
        int32 Pruned = 0;              // library entries removed (not collected under -Prune; sub-objects; failed rebuilds)
        int32 ExtraAssetMeshes = 0;    // distinct bakeable meshes FBakeOptions::ExtraAssets named
        int32 ExtraAssetMeshesUnplaced = 0;   // ...of which no map (or loaded level) of this bake places — what the list is for
    };

    struct FBakeOptions
    {
        /** Remove every library entry that is not among this bake's collected meshes (the maps'
         *  AND the extra assets'). */
        bool bPrune = false;
        /** Assets to collect meshes from BESIDES the maps — what a runtime-SPAWNED actor uses, which
         *  no map places. One entry per asset, in the forms `CollectStaticMeshesFromAsset` reads. */
        TArray<FString> ExtraAssets;
        /** The library asset to bake into; null = the configured one (`GetConfiguredLibraryPath`). */
        FSoftObjectPath LibraryPath;
    };

    /** The ADR-0038 parity measurement over real meshes (the commandlet's `-Parity`): for each
     *  mesh, the baked-then-folded mean against a direct triangle build under a fixed set of
     *  rotations, uniform and non-uniform scales and suns. Returns one summary line per transform
     *  class (worst |mean error|, which mesh, how many meshes exceed 1e-3).
     *  @param Meshes  The meshes to measure; a destroyed one, or one BuildFromTriangles cannot
     *                 read, is skipped and not counted.
     *  @return Two lines: "rotation/uniform" (2 transforms) and "NON-UNIFORM" (3), each over 3
     *          suns, with the number of meshes measured. */
    REALISTICSENSORS_API TArray<FString> MeasureFoldParity(const TArray<TWeakObjectPtr<UStaticMesh>>& Meshes);

    /** Every UStaticMesh a map's static-mesh components (incl. ISM/HISM, spline meshes, child
     *  actor templates) carry — persistent level, external actors (a non-partitioned OFPA level
     *  loads them with the level) and, recursively, its streaming sublevels. Hidden components are
     *  INCLUDED: a hidden component can be shown at runtime, and baking a spare table is free. A
     *  World Partition map has every on-disk actor package loaded first (the level load skips them).
     *  @param MapPackageName  The map's long package name; loaded if it is not in memory.
     *  @param OutMeshes       Gains every mesh found (added to, not reset).
     *  @param OutErrors       Gains a line for a map or sublevel that does not load as a map, and
     *                         for each World Partition actor package that does not load. */
    REALISTICSENSORS_API void CollectStaticMeshesFromMap(const FString& MapPackageName,
                                                         TSet<UStaticMesh*>& OutMeshes,
                                                         TArray<FString>& OutErrors);

    /** The same collection over an already-loaded world's levels (the console command's
     *  no-argument form).
     *  @param World      The world whose currently loaded levels are walked; null adds nothing.
     *  @param OutMeshes  Gains every mesh found (added to, not reset). */
    REALISTICSENSORS_API void CollectStaticMeshesFromWorld(const UWorld* World, TSet<UStaticMesh*>& OutMeshes);

    /**
     * Every UStaticMesh one EXTRA ASSET entry names (`FBakeOptions::ExtraAssets`). Three forms:
     *   - a static mesh asset (`/Game/Props/SM_Tower`, or the full `/Game/Props/SM_Tower.SM_Tower`)
     *     -> that mesh;
     *   - a Blueprint asset (`/Game/Drone/BP_Iris`, with or without the class's `_C`) -> every
     *     static mesh its components reference: for the generated class and every Blueprint parent
     *     class up the chain, each SimpleConstructionScript node's component template, each
     *     template of a component a construction script adds (an AddComponent node's:
     *     `UBlueprintGeneratedClass::ComponentTemplates`) and each inherited-component override
     *     (InheritableComponentHandler); the class default object's native default sub-objects;
     *     and, through a UChildActorComponent, the child actor's class (walked the same way) and
     *     its template. Any UStaticMeshComponent subclass counts (instanced ones too). `/Pkg/X_C`
     *     is read as `/Pkg/X` only when that is a Blueprint;
     *   - a content folder, ending in `/` (`/Game/Vehicles/`) -> every UStaticMesh asset under it,
     *     recursively (asset registry).
     * The Blueprint walk reads TEMPLATES only. A mesh ASSIGNED by a construction script or at
     * runtime (SetStaticMesh, a spawned component) is NOT seen: name that mesh, or its folder.
     * An entry that is none of the three, a folder with no static mesh under it, a mesh in a
     * folder that does not load, a Blueprint with no compiled class, or a Blueprint in which the
     * walk finds no static mesh adds a line to `OutErrors` (which fails the bake): an entry that
     * silently named nothing is the failure this list exists to close.
     *
     * @param AssetPath  The entry, trimmed of surrounding whitespace; one not starting with `/` is
     *                   an error. A BlueprintGeneratedClass object named directly is walked too.
     * @param OutMeshes  Gains every mesh found (added to, not reset). A failed asset entry adds
     *                   nothing; a folder entry adds every mesh under it that loaded, even when
     *                   others did not.
     * @param OutErrors  Gains one `extra asset '<entry>': <why>` line per problem.
     */
    REALISTICSENSORS_API void CollectStaticMeshesFromAsset(const FString& AssetPath,
                                                           TSet<UStaticMesh*>& OutMeshes,
                                                           TArray<FString>& OutErrors);

    /** Build every missing or stale table for `Meshes` into `Library` (in memory; nothing saved).
     *  Always drops entries for generated sub-objects and for meshes whose rebuild FAILED (an old
     *  table is never kept for a mesh the builder can no longer read); with `bPrune`, also every
     *  entry whose mesh is not in `Meshes`.
     *  @param Library  Changed in memory: tables added or replaced, entries removed, then sorted by
     *                  mesh path (compared ignoring case). Entries with a sub-object path, and
     *                  loaded generated sub-objects, are always removed too.
     *  @param Meshes   The meshes to vouch for; null entries are skipped.
     *  @param bPrune   Also remove every entry this call did not vouch for (fresh or rebuilt).
     *  @param Report   Added to, not reset: MeshesSeen, Fresh, Built, Failed and Pruned. */
    REALISTICSENSORS_API void BakeInto(URsMeshSunTableLibrary& Library, const TArray<UStaticMesh*>& Meshes,
                                       bool bPrune, FBakeReport& Report);

    /**
     * The whole bake (ADR-0038 decision 4): collect meshes from `MapPackageNames` (plus `World`'s
     * loaded levels when non-null, plus `Options.ExtraAssets`, plus the engine basic shapes the
     * stage scripts spawn by path), drop generated sub-objects, load or create the library, bake
     * (and prune), SAVE it when it changed, reset the resolve cache. `MapPackageNames` may be empty
     * (an assets-only bake). Returns false on a map error, an extra asset that named no mesh, an
     * engine basic shape that does not load, a library that cannot be loaded or created (the path
     * is unset, names an asset of another class, or names a package that exists but does not
     * load), a mesh the builder could not read, or a failed save — the report says which.
     * A COLLECTION error (`FBakeReport::Errors`: a map, an extra asset, a basic shape) returns
     * false BEFORE the library is loaded: nothing is built, pruned or saved, so a failed entry
     * never costs the tables it would have accounted for. A mesh the BUILDER cannot read is
     * different: the bake goes on, and that mesh's old table is dropped on purpose (BakeInto).
     *
     * A library package that EXISTS but does not load (TryLoad fails: a corrupt file, or an asset
     * name that does not match the path) is refused, not treated as absent: false, with an error
     * naming the package, before anything is built — so nothing is created or saved over the file,
     * and no table of a mesh this bake does not collect is lost.
     *
     * @param MapPackageNames  The maps to collect from, with their streaming sublevels.
     * @param World            When not null, its loaded levels are collected too.
     * @param Options          Extra assets, bPrune, and the library path (null = the configured
     *                         one). A fresh library is created only when the package does not
     *                         exist.
     * @param Report           Filled with the collection errors, the bake's counts and the meshes
     *                         baked.
     * @param OutSummary       One summary line, set on every return.
     * @return true when nothing failed: no collection error, the library loaded or was created,
     *         every mesh built, and the save (made only when the library was created, a table
     *         was built, or an entry pruned) succeeded.
     */
    REALISTICSENSORS_API bool BakeMapsAndSave(const TArray<FString>& MapPackageNames, const UWorld* World,
                                              const FBakeOptions& Options, FBakeReport& Report,
                                              FString& OutSummary);

    /** What a bake entry point was asked for, as parsed from its arguments. */
    struct FBakeArguments
    {
        TArray<FString> Maps;
        TArray<FString> ExtraAssets;
        bool bPrune = false;
        bool bParity = false;
    };

    /** The commandlet's parameters: `-Maps=A+B`, `-Assets=A+B`, `-Prune`, `-Parity`, and any bare
     *  token starting with `/` as one more map. Lists are `+`-joined; surrounding quotes and empty
     *  items are dropped. False (and why) when `-Maps=` or `-Assets=` is given MORE THAN ONCE —
     *  the engine's switch parser would keep one and the other's tables would be pruned — or when
     *  neither names anything.
     *  @param Params    The commandlet's parameter string. Switch names are matched ignoring case;
     *                   an unknown switch or a token starting with neither `-` nor `/` is ignored.
     *  @param Out       Reset, then filled.
     *  @param OutError  The reason, set only on false.
     *  @return false on a repeated `-Maps=` or `-Assets=`, or when no map and no asset is named;
     *          true otherwise. */
    REALISTICSENSORS_API bool ParseBakeCommandletParams(const FString& Params, FBakeArguments& Out,
                                                        FString& OutError);

    /** The console command's arguments: ONE `Assets=<A+B>` is the extra assets, every other
     *  argument a map name (none = the loaded world's levels). False (and why) on a second
     *  `Assets=`. `bPrune` / `bParity` are not console options.
     *  @param Args      The console arguments. `Assets=` is matched ignoring case; any other
     *                   argument, its surrounding quotes trimmed, is a map unless it is then empty.
     *  @param Out       Reset, then filled; bPrune and bParity stay false.
     *  @param OutError  The reason, set only on false.
     *  @return false on a second `Assets=`; true otherwise, including when nothing is named. */
    REALISTICSENSORS_API bool ParseBakeConsoleArgs(const TArray<FString>& Args, FBakeArguments& Out,
                                                   FString& OutError);
#endif
}
