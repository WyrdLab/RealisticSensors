// MeshSunTable.cpp — the baked per-mesh sun-exposure tables' RUNTIME half (ADR-0038): binning,
// the transform fold, the resolver every build uses, and (WITH_EDITOR) the one triangle walk.
// The bake that writes the library asset is MeshSunTableBake.cpp.
#include "Thermal/MeshSunTable.h"

#include "Async/ParallelFor.h"
#include "Control/ThermalWorldSubsystem.h"   // MeshSunTableLibrary — the configured asset path
#include "Engine/StaticMesh.h"
#include "Misc/PackageName.h"
#include "PhysicsEngine/BodySetup.h"   // a mesh's simple collision shapes
#include "StaticMeshResources.h"   // FStaticMeshRenderData: the fingerprint's cached counts + bounds (no triangles)
#include "UObject/Package.h"
#include "UObject/WeakObjectPtr.h"

#if WITH_EDITOR
#include "Hash/CityHash.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogRsMeshSun, Log, All);

namespace RS::Thermal::MeshSun
{
    namespace
    {
        /** Standard concentric-octahedron map; the lower hemisphere folds out to the corners.
         *  `SignNotZero` must return +1 at 0 or the axis normals land in two different bins
         *  depending on a float sign bit. */
        FORCEINLINE float SignNotZero(float V) { return (V >= 0.0f) ? 1.0f : -1.0f; }

        FVector2f OctEncode(const FVector3f& N)
        {
            const float L1 = FMath::Abs(N.X) + FMath::Abs(N.Y) + FMath::Abs(N.Z);
            if (L1 <= UE_SMALL_NUMBER) { return FVector2f(0.5f, 0.5f); }
            const FVector3f P = N / L1;
            float X = P.X;
            float Y = P.Y;
            if (P.Z < 0.0f)
            {
                const float NewX = (1.0f - FMath::Abs(P.Y)) * SignNotZero(P.X);
                const float NewY = (1.0f - FMath::Abs(P.X)) * SignNotZero(P.Y);
                X = NewX;
                Y = NewY;
            }
            return FVector2f(X * 0.5f + 0.5f, Y * 0.5f + 0.5f);
        }

        /** Process-wide resolver state. Game thread only (ComputeActorSunPatternMean and the bake
         *  both run there). */
        struct FCacheEntry
        {
            FResolved Result;
#if WITH_EDITOR
            /** The geometry key the entry was resolved against. Recomputed and compared on EVERY hit:
             *  a reimport or edit rebuilds the render data (new derived-data key), and a pointer
             *  compare alone can be fooled when the rebuilt FStaticMeshRenderData reuses the freed
             *  one's address. */
            uint64 GeometryKey = 0;
#endif
        };

        /** What the fingerprint compares, read from the LIVE mesh: cached counts and serialised
         *  bounds only — no vertex or index data is touched, so this runs in a packaged build. */
        struct FFingerprint
        {
            bool bHasRenderData = false;
            int32 NumIndices = 0;
            int32 NumVertices = 0;
            FVector3f Origin = FVector3f::ZeroVector;
            FVector3f Extent = FVector3f::ZeroVector;
        };

        FFingerprint ReadFingerprint(const UStaticMesh* Mesh)
        {
            FFingerprint F;
            const FStaticMeshRenderData* RD = Mesh ? Mesh->GetRenderData() : nullptr;
            if (!RD) { return F; }
            F.bHasRenderData = true;
            F.Origin = FVector3f(RD->Bounds.Origin);
            F.Extent = FVector3f(RD->Bounds.BoxExtent);
            if (RD->LODResources.Num() > 0)
            {
                // CACHED counts: they survive the CPU copy being discarded in a cook (they are the
                // reason the old runtime walk could not use them as a residency test).
                F.NumIndices  = (int32)RD->LODResources[0].IndexBuffer.GetNumIndices();
                F.NumVertices = (int32)RD->LODResources[0].VertexBuffers.PositionVertexBuffer.GetNumVertices();
            }
            return F;
        }

        /** True when `T` was baked from the geometry `F` describes. A live count of 0 (a LOD0 the
         *  cook stripped for this platform) is not compared — the bounds still are. */
        bool FingerprintMatches(const FRsMeshSunTable& T, const FFingerprint& F, FString& OutWhy)
        {
            if (!F.bHasRenderData) { OutWhy = TEXT("the mesh has no render data"); return false; }
            TArray<FString> Diffs;
            if (F.NumIndices > 0 && F.NumIndices != T.Lod0NumIndices)
            {
                Diffs.Add(FString::Printf(TEXT("LOD0 indices %d, baked %d"), F.NumIndices, T.Lod0NumIndices));
            }
            if (F.NumVertices > 0 && F.NumVertices != T.Lod0NumVertices)
            {
                Diffs.Add(FString::Printf(TEXT("LOD0 vertices %d, baked %d"), F.NumVertices, T.Lod0NumVertices));
            }
            // Bounds are serialised floats from the same build, so they normally match exactly; the
            // tolerance only absorbs a float/double round trip (1 um + 1e-5 of the mesh's size).
            const float Tol = 1e-4f + 1e-5f * FMath::Max(1.0f, T.BoundsExtent.GetMax());
            if (!F.Origin.Equals(T.BoundsOrigin, Tol) || !F.Extent.Equals(T.BoundsExtent, Tol))
            {
                Diffs.Add(FString::Printf(TEXT("bounds origin (%.3f,%.3f,%.3f) extent (%.3f,%.3f,%.3f), baked (%.3f,%.3f,%.3f) (%.3f,%.3f,%.3f)"),
                    F.Origin.X, F.Origin.Y, F.Origin.Z, F.Extent.X, F.Extent.Y, F.Extent.Z,
                    T.BoundsOrigin.X, T.BoundsOrigin.Y, T.BoundsOrigin.Z,
                    T.BoundsExtent.X, T.BoundsExtent.Y, T.BoundsExtent.Z));
            }
            if (Diffs.Num() == 0) { return true; }
            OutWhy = FString::Join(Diffs, TEXT("; "));
            return false;
        }

        /** The boxes of one mesh, and in an editor the geometry key they were found for (as FCacheEntry). */
        struct FBoxesEntry
        {
            TSharedPtr<const TArray<FRsMeshBox>> Boxes;
            uint64 GeometryKey = 0;
        };

        struct FResolverState
        {
            TMap<TWeakObjectPtr<const UStaticMesh>, FBoxesEntry> Boxes;
            TMap<TWeakObjectPtr<const UStaticMesh>, FCacheEntry> Cache;
            TMap<FSoftObjectPath, TSharedPtr<const FRsMeshSunTable>> LibraryTables;
            bool bLibraryLoaded = false;
            bool bOverrideActive = false;
            TWeakObjectPtr<const URsMeshSunTableLibrary> Override;
            bool bInMemoryBakeEnabled = true;
            int32 InMemoryBakes = 0;
            uint32 InsertsSinceSweep = 0;
            bool bLoggedMissingLibrary = false;
            uint32 Generation = 1;   // GetResolveGeneration: moved at every reset
        };

        FResolverState& State()
        {
            static FResolverState S;
            return S;
        }

        void EnsureLibraryLoaded(FResolverState& S)
        {
            if (S.bLibraryLoaded) { return; }
            S.bLibraryLoaded = true;
            S.LibraryTables.Reset();

            const URsMeshSunTableLibrary* Lib = nullptr;
            if (S.bOverrideActive)
            {
                Lib = S.Override.Get();
            }
            else
            {
                const FSoftObjectPath Path = GetConfiguredLibraryPath();
                if (!Path.IsNull())
                {
                    Lib = Cast<URsMeshSunTableLibrary>(Path.ResolveObject());
                    // Probe before loading: a load of an absent package logs its own warning, and an
                    // editor project that has never baked is a normal state, not a fault.
                    if (!Lib && FPackageName::DoesPackageExist(Path.GetLongPackageName()))
                    {
                        Lib = Cast<URsMeshSunTableLibrary>(Path.TryLoad());
                    }
                }
                if (!Lib && !S.bLoggedMissingLibrary)
                {
                    S.bLoggedMissingLibrary = true;
#if WITH_EDITOR
                    UE_LOG(LogRsMeshSun, Log,
                        TEXT("[MeshSunTable] library %s not found — every mesh's table is baked in memory "
                             "on demand (editor). A packaged build needs it: rs.Thermal.BakeMeshSunTables."),
                        *Path.ToString());
#else
                    UE_LOG(LogRsMeshSun, Error,
                        TEXT("[MeshSunTable] library %s not found in this build — NO static mesh has a "
                             "sun-exposure table, so every one is excluded from its PatternMean "
                             "(ADR-0038). Bake it before cooking: rs.Thermal.BakeMeshSunTables / "
                             "-run=RsBakeMeshSunTables (tools/package/package.sh does)."),
                        *Path.ToString());
#endif
                }
            }
            if (!Lib) { return; }
            for (const FRsMeshSunTable& T : Lib->Tables)
            {
                S.LibraryTables.Add(T.Mesh.ToSoftObjectPath(), MakeShared<const FRsMeshSunTable>(T));
            }
        }
    }

    // ------------------------------------------------------------------------------------------
    int32 OctBinIndex(const FVector3f& N)
    {
        const FVector2f UV = OctEncode(N);
        const int32 U = FMath::Clamp((int32)(UV.X * BinsPerAxis), 0, BinsPerAxis - 1);
        const int32 V = FMath::Clamp((int32)(UV.Y * BinsPerAxis), 0, BinsPerAxis - 1);
        return V * BinsPerAxis + U;
    }

    FBinAccumulator::FBinAccumulator()
    {
        AccumN.Init(FVector3f::ZeroVector, NumBins);
        AccumA.Init(0.0f, NumBins);
    }

    void FBinAccumulator::Add(const FVector3f& UnitN, float Area)
    {
        const int32 Bin = OctBinIndex(UnitN);
        AccumN[Bin] += UnitN * Area;
        AccumA[Bin] += Area;
    }

    void FBinAccumulator::Compact(TArray<FVector3f>& OutNormals, TArray<float>& OutAreas,
                                  float& OutTotalArea) const
    {
        OutNormals.Reset();
        OutAreas.Reset();
        OutTotalArea = 0.0f;
        // JENSEN BIAS: the per-capture `saturate` is applied to the dot of each bin's MEAN
        // direction, i.e. AFTER the averaging, so a bin STRADDLING the terminator reports
        // max(0, dot(mean N, Sun)) where the true answer is mean(max(0, dot(N, Sun))). The first is
        // never larger, so a CURVED mesh is biased DOWN — ESTIMATED (not measured) at about -5e-4
        // on the engine sphere at 32x32, since only the ~one bin-row along the terminator is mixed.
        // A flat face is exact (one normal, so the two orders agree).
        for (int32 b = 0; b < NumBins; ++b)
        {
            if (AccumA[b] <= 0.0f) { continue; }
            // A bin whose normals CANCELLED has no direction. Judged RELATIVE to the bin's own area
            // (the length of its mean unit normal), not on the raw area-weighted sum: an absolute
            // threshold in the mesh's unscaled cm^2 dropped every bin of a tiny-authored mesh that
            // a component then scales up (review A8, 2026-09-29).
            const float SumLen = AccumN[b].Size();
            if (SumLen <= 1e-4f * AccumA[b]) { continue; }
            const FVector3f Dir = AccumN[b] / SumLen;
            OutNormals.Add(Dir);
            OutAreas.Add(AccumA[b]);
            OutTotalArea += AccumA[b];
        }
    }

    void FoldTransformed(const FRsMeshSunTable& Local, const FTransform& Xf, FBinAccumulator& Acc)
    {
        // w = s_d · cof(S) · n, cof(S) = (sy sz, sx sz, sx sy), s_d = the builder's NormalSign
        // (-1 when det S < 0, else +1). For a non-singular S that is |det S|·S^-1·n; the cofactor
        // form stays finite at a ZERO scale component (a flattened mesh keeps the area of the faces
        // perpendicular to the flattened axis and loses the rest, as it renders), and taking s_d
        // exactly as BuildFromTriangles does keeps the two agreeing there too — sgn-per-axis did
        // not at scale (0,-1,1) (review A9). Ref: a face (area a, unit n) under linear map M has
        // area a·|det M|·|M^-T n| and normal M^-T n / |M^-T n| (Nanson's relation); the transformed
        // cross product is cof(M)·(e2 x e1), with M = R·S.
        const FVector S = Xf.GetScale3D();
        const double Sd = (Xf.GetDeterminant() < 0.0) ? -1.0 : 1.0;
        const FVector3f C((float)(Sd * S.Y * S.Z), (float)(Sd * S.X * S.Z), (float)(Sd * S.X * S.Y));
        // Relative threshold for "flattened to nothing": against the largest cofactor, so a mesh
        // scaled far DOWN keeps its bins (an absolute epsilon dropped them all).
        const float CMax = C.GetAbsMax();
        if (CMax <= 0.0f) { return; }
        const FQuat4f Q(Xf.GetRotation());
        const int32 N = FMath::Min(Local.BinNormals.Num(), Local.BinAreas.Num());
        for (int32 b = 0; b < N; ++b)
        {
            const FVector3f W = C * Local.BinNormals[b];
            const float Len = W.Size();
            if (Len <= 1e-6f * CMax) { continue; }   // the bin's faces were flattened to nothing
            Acc.Add(Q.RotateVector(W / Len), Local.BinAreas[b] * Len);
        }
    }

    double MeanOver(const TArray<FVector3f>& Normals, const TArray<float>& Areas, float TotalArea,
                    const FVector& SunDirToward)
    {
        if (TotalArea <= 0.0f) { return 0.0; }
        const FVector3f SunF((FVector3f)SunDirToward.GetSafeNormal());
        double Acc = 0.0;
        const int32 N = FMath::Min(Normals.Num(), Areas.Num());
        for (int32 b = 0; b < N; ++b)
        {
            Acc += (double)Areas[b] * (double)FMath::Max(0.0f, FVector3f::DotProduct(Normals[b], SunF));
        }
        return Acc / (double)TotalArea;
    }

    // ------------------------------------------------------------------------------------------
    namespace
    {
        /** A mesh without readable triangles: its simple collision shapes as boxes when they are few enough, else its bounds. */
        TArray<FRsMeshBox> BoxesOfCollision(const UStaticMesh& Mesh)
        {
            TArray<FBox> Shapes;
            if (const UBodySetup* const Body = Mesh.GetBodySetup())
            {
                const FKAggregateGeom& Geom = Body->AggGeom;
                for (const FKBoxElem& One : Geom.BoxElems) { Shapes.Add(One.CalcAABB(FTransform::Identity, 1.0f)); }
                for (const FKSphereElem& One : Geom.SphereElems) { Shapes.Add(One.CalcAABB(FTransform::Identity, 1.0f)); }
                for (const FKSphylElem& One : Geom.SphylElems) { Shapes.Add(One.CalcAABB(FTransform::Identity, 1.0f)); }
                for (const FKConvexElem& One : Geom.ConvexElems) { Shapes.Add(One.ElemBox.TransformBy(One.GetTransform())); }
            }
            Shapes.RemoveAll([](const FBox& Box) { return !Box.IsValid; });
            auto AsBox = [](const FBox& Box)
            {
                FRsMeshBox Out;
                Out.Centre = FVector3f(Box.GetCenter());
                Out.Half = FVector3f(Box.GetExtent());
                return Out;
            };
            const FBox Bounds = Mesh.GetBoundingBox();
            TArray<FRsMeshBox> Out;
            if (!Bounds.IsValid) { return Out; }
            Out.Add(AsBox(Bounds));
            if (Shapes.Num() == 0 || Shapes.Num() > Mirror::MaxMeshBoxes) { Shapes = { Bounds }; }
            for (const FBox& Shape : Shapes) { Out.Add(AsBox(Shape)); }
            return Out;
        }

        /** The library's boxes of a mesh whose table is fresh (as Resolve asks it), or null. */
        TSharedPtr<const TArray<FRsMeshBox>> BoxesOfLibrary(FResolverState& S, const UStaticMesh& Mesh, [[maybe_unused]] const uint64 LiveKey)
        {
            EnsureLibraryLoaded(S);
            const TSharedPtr<const FRsMeshSunTable> Table = S.LibraryTables.FindRef(FSoftObjectPath(&Mesh));
            FString Why;
            if (!Table || Table->Boxes.Num() == 0 || !FingerprintMatches(*Table, ReadFingerprint(&Mesh), Why)) { return nullptr; }
#if WITH_EDITOR
            if (LiveKey == 0 || Table->GeometryKey != LiveKey) { return nullptr; }
#endif
            return TSharedPtr<const TArray<FRsMeshBox>>(Table, &Table->Boxes);
        }
    }

    void PrepareBoxes(TConstArrayView<const UStaticMesh*> Meshes)
    {
        struct FWork
        {
            const UStaticMesh* Mesh = nullptr;
            uint64 Key = 0;
            TArray<FRsMeshBox> Boxes;
        };
        FResolverState& S = State();
        TArray<FWork> Work;
        for (const UStaticMesh* const Mesh : Meshes)
        {
            if (!Mesh) { continue; }
            uint64 Key = 0;
#if WITH_EDITOR
            Key = ComputeGeometryKey(Mesh);   // waits for a mesh still being built, so what follows reads a finished one
#endif
            if (const FBoxesEntry* const Known = S.Boxes.Find(Mesh); Known && Known->GeometryKey == Key) { continue; }
            if (IsGeneratedSubObjectMesh(Mesh))   // it never has a table, and every build must find the same boxes
            {
                S.Boxes.Add(Mesh, FBoxesEntry{ MakeShared<const TArray<FRsMeshBox>>(BoxesOfCollision(*Mesh)), Key });
            }
            else if (const TSharedPtr<const TArray<FRsMeshBox>> Stored = BoxesOfLibrary(S, *Mesh, Key)) { S.Boxes.Add(Mesh, FBoxesEntry{ Stored, Key }); }
            else { Work.Add(FWork{ Mesh, Key, {} }); }
        }
        if (Work.Num() == 0) { return; }
#if WITH_EDITOR
        if (S.bInMemoryBakeEnabled)
        {
            ParallelFor(TEXT("RsMeshBoxes"), Work.Num(), 1, [&Work](const int32 i) { BuildBoxes(Work[i].Mesh, Work[i].Boxes); });
        }
#endif
        int32 NumWithout = 0;
        FString First;
        for (FWork& One : Work)
        {
            if (One.Boxes.Num() == 0)
            {
                if (NumWithout++ == 0) { First = One.Mesh->GetPathName(); }
                One.Boxes = BoxesOfCollision(*One.Mesh);
            }
            S.Boxes.Add(One.Mesh, FBoxesEntry{ MakeShared<const TArray<FRsMeshBox>>(MoveTemp(One.Boxes)), One.Key });
        }
        if (NumWithout > 0)   // each mesh is said once: from now on it is known
        {
            UE_LOG(LogRsMeshSun, Warning, TEXT("[MeshSunTable] %d mesh(es) have no baked boxes for the mirrors, the first %s: each stands in them as its collision shapes ")
                TEXT("or its bounds. Bake again before cooking: rs.Thermal.BakeMeshSunTables."), NumWithout, *First);
        }
        for (auto It = S.Boxes.CreateIterator(); It; ++It) { if (!It.Key().IsValid()) { It.RemoveCurrent(); } }
    }

    TSharedPtr<const TArray<FRsMeshBox>> ResolveBoxes(const UStaticMesh* const Mesh)
    {
        if (!Mesh) { return nullptr; }
        PrepareBoxes(MakeArrayView(&Mesh, 1));
        const FBoxesEntry* const Found = State().Boxes.Find(Mesh);
        return Found && Found->Boxes && Found->Boxes->Num() > 1 ? Found->Boxes : nullptr;
    }

    FSoftObjectPath GetConfiguredLibraryPath()
    {
        return GetDefault<UThermalWorldSubsystem>()->MeshSunTableLibrary;
    }

    void ResetResolveCache()
    {
        FResolverState& S = State();
        S.Cache.Reset();
        S.Boxes.Reset();
        S.LibraryTables.Reset();
        S.bLibraryLoaded = false;
        S.bLoggedMissingLibrary = false;
        ++S.Generation;
    }

    uint32 GetResolveGeneration() { return State().Generation; }

    int32 GetInMemoryBakeCount() { return State().InMemoryBakes; }

    void SetInMemoryBakeEnabledForTest(bool bEnabled)
    {
        State().bInMemoryBakeEnabled = bEnabled;
        ResetResolveCache();
    }

    void SetLibraryOverrideForTest(const URsMeshSunTableLibrary* Library)
    {
        FResolverState& S = State();
        S.bOverrideActive = (Library != nullptr);
        S.Override = Library;
        ResetResolveCache();
    }

    bool IsGeneratedSubObjectMesh(const UStaticMesh* Mesh)
    {
        if (!Mesh) { return false; }
        const UPackage* Pkg = Cast<UPackage>(Mesh->GetOuter());
        if (!Pkg) { return true; }   // a sub-object of an actor or component (a landscape's Nanite mesh)
        // Created at runtime (a procedural mesh, a test's copy): not a generated sub-object of CONTENT. An editor
        // build measures it in memory; a packaged build has no table for it and says so (Error + count).
        if (Pkg == GetTransientPackage()) { return false; }
        // A top-level object of an ACTOR package (one-file-per-actor: HLOD instancing meshes, a landscape proxy's
        // Nanite mesh) — MEASURED 2026-09-29: M_Default's 64 StaticMesh_HLOD0_Instancing_0 meshes have a package
        // outer, so "outer is not a package" alone missed every one of them.
        const FString PkgName = Pkg->GetName();
        if (PkgName.Contains(TEXT("/__ExternalActors__/")) || PkgName.Contains(TEXT("/__ExternalObjects__/")))
        {
            return true;
        }
        // Not its package's main asset (an asset is /Path/Name.Name): something else's by-product.
        return FPackageName::GetShortName(PkgName) != Mesh->GetName();
    }

    FResolved Resolve(const UStaticMesh* Mesh)
    {
        FResolved Out;
        if (!Mesh)
        {
            Out.Detail = TEXT("no mesh");
            return Out;
        }
        if (IsGeneratedSubObjectMesh(Mesh))
        {
            // ADR-0038 (review A5): identical in every build — never baked, never folded.
            Out.Source = ESource::ExcludedByDesign;
            Out.Detail = TEXT("not measurable by design (generated sub-object)");
            return Out;
        }
        FResolverState& S = State();

#if WITH_EDITOR
        // The key is recomputed on EVERY lookup, cache hits included (review A2): it is a CityHash
        // of the render data's derived-data key string, cheap beside the actor-table work around it.
        const uint64 LiveKey = ComputeGeometryKey(Mesh);
#endif
        if (const FCacheEntry* Hit = S.Cache.Find(Mesh))
        {
#if WITH_EDITOR
            if (Hit->GeometryKey == LiveKey)
#endif
            {
                return Hit->Result;
            }
        }

        EnsureLibraryLoaded(S);
        const TSharedPtr<const FRsMeshSunTable> LibTable = S.LibraryTables.FindRef(FSoftObjectPath(Mesh));

        // FRESH = the fingerprint matches (every build) and, in an editor build, the key does too.
        FString StaleWhy;
        bool bFresh = LibTable.IsValid() && FingerprintMatches(*LibTable, ReadFingerprint(Mesh), StaleWhy);
#if WITH_EDITOR
        if (bFresh && (LiveKey == 0 || LibTable->GeometryKey != LiveKey))
        {
            bFresh = false;
            StaleWhy = TEXT("geometry key changed");
        }
#endif

        if (bFresh)
        {
            Out.Table  = LibTable;
            Out.Source = ESource::Library;
        }
#if WITH_EDITOR
        else if (S.bInMemoryBakeEnabled)
        {
            // ADR-0038 decision 3: missing or STALE -> built from triangles, in memory only. The
            // library asset is not touched (never dirtied or saved from PIE / -game / a capture).
            TSharedRef<FRsMeshSunTable> Built = MakeShared<FRsMeshSunTable>();
            FString WhyNot;
            if (BuildFromTriangles(Mesh, FTransform::Identity, *Built, &WhyNot))
            {
                ++S.InMemoryBakes;
                Out.Table  = Built;
                Out.Source = ESource::BakedInMemory;
                UE_LOG(LogRsMeshSun, Verbose,
                    TEXT("[MeshSunTable] %s: %s in the library — baked in memory (%d triangles, %d bins)."),
                    *Mesh->GetPathName(), LibTable.IsValid() ? *(TEXT("STALE (") + StaleWhy + TEXT(")")) : TEXT("absent"),
                    Built->NumTriangles, Built->BinNormals.Num());
            }
            else
            {
                Out.Source = ESource::BuildFailed;
                Out.Detail = WhyNot;
            }
        }
#endif
        else
        {
            Out.Source = ESource::Missing;
            Out.Detail = LibTable.IsValid()
                ? FString::Printf(TEXT("the baked table is STALE (%s) — the mesh changed since the bake"), *StaleWhy)
                : FString(TEXT("no baked sun-exposure table"));
        }

        // Sweep entries whose mesh was garbage-collected, on a fixed insert cadence.
        if (++S.InsertsSinceSweep >= 256u)
        {
            S.InsertsSinceSweep = 0u;
            for (auto It = S.Cache.CreateIterator(); It; ++It)
            {
                if (!It.Key().IsValid()) { It.RemoveCurrent(); }
            }
        }
        FCacheEntry& E = S.Cache.Add(Mesh);
        E.Result = Out;
#if WITH_EDITOR
        E.GeometryKey = LiveKey;
#endif
        return Out;
    }

#if WITH_EDITOR
    namespace
    {
        /** Every triangle of a mesh's LOD0 with valid corners, and where its three indices start.
         *  @return false (and why) when LOD0 is absent or the CPU cannot read it. */
        bool ForEachTriangle(const UStaticMesh& Mesh, FString& OutWhyNot, TFunctionRef<void(const FVector3f (&P)[3], int32 FirstIndex)> Each)
        {
            const FStaticMeshRenderData* RD = Mesh.GetRenderData();
            if (!RD || RD->LODResources.Num() == 0) { OutWhyNot = TEXT("no LOD0 render data"); return false; }

            const FStaticMeshLODResources& LOD = RD->LODResources[0];
            const FPositionVertexBuffer&   PVB = LOD.VertexBuffers.PositionVertexBuffer;
            const FRawStaticIndexBuffer&   IB  = LOD.IndexBuffer;

            // CPU RESIDENCY. GetNumIndices() and GetNumVertices() report CACHED counts that survive the
            // CPU copy being discarded, so neither is a residency test; GetAllowCPUAccess() is the flag
            // the discard is driven from and GetIndexDataSize() the index storage's real byte count.
            // An editor build keeps the CPU copies, which is why the bake runs there (ADR-0038).
            if (IB.GetNumIndices() == 0 || IB.GetIndexDataSize() == 0
                || PVB.GetNumVertices() == 0 || !PVB.GetAllowCPUAccess())
            {
                OutWhyNot = FString::Printf(
                    TEXT("LOD0 render data is not CPU-readable (indices %d/%d bytes, verts %u, CPU access %d)"),
                    IB.GetNumIndices(), IB.GetIndexDataSize(), PVB.GetNumVertices(),
                    PVB.GetAllowCPUAccess() ? 1 : 0);
                return false;
            }

            const FIndexArrayView Indices = IB.GetArrayView();
            const int32  NumIdx = Indices.Num();
            const uint32 NumVts = PVB.GetNumVertices();

            for (int32 i = 0; i + 2 < NumIdx; i += 3)
            {
                const uint32 I0 = Indices[i], I1 = Indices[i + 1], I2 = Indices[i + 2];
                if (I0 >= NumVts || I1 >= NumVts || I2 >= NumVts) { continue; }
                const FVector3f P[3] = { PVB.VertexPosition(I0), PVB.VertexPosition(I1), PVB.VertexPosition(I2) };
                Each(P, i);
            }
            return true;
        }
    }

    uint64 ComputeGeometryKey(const UStaticMesh* Mesh)
    {
        // WHY the render data's derived-data key: it is the engine's own identity for "the render
        // data built from THIS source geometry with THESE build settings" — it embeds the source
        // mesh description's content hash, so a reimport or an in-editor edit changes it, and it is
        // already computed (no triangle read to validate a table). It also moves on build-setting
        // or engine DDC-version changes that leave the triangles alone; those rebake needlessly,
        // which is the conservative direction. Editor-only data: a packaged build has no key and
        // trusts its (freshly baked) library.
        const FStaticMeshRenderData* RD = Mesh ? Mesh->GetRenderData() : nullptr;
        if (!RD || RD->DerivedDataKey.IsEmpty()) { return 0; }
        const FTCHARToUTF8 Utf8(*RD->DerivedDataKey);
        const uint64 H = CityHash64(Utf8.Get(), (uint32)Utf8.Length());
        return H != 0 ? H : 1;   // 0 is reserved for "no key"
    }

    bool IsTableFreshForMesh(const FRsMeshSunTable& Table, const UStaticMesh* Mesh, FString* OutWhyStale)
    {
        FString Why;
        bool bFresh = FingerprintMatches(Table, ReadFingerprint(Mesh), Why);
        if (bFresh)
        {
            const uint64 Key = ComputeGeometryKey(Mesh);
            if (Key == 0 || Table.GeometryKey != Key) { bFresh = false; Why = TEXT("geometry key changed"); }
        }
        if (!bFresh && OutWhyStale) { *OutWhyStale = Why; }
        return bFresh;
    }

    bool BuildFromTriangles(const UStaticMesh* Mesh, const FTransform& Xf, FRsMeshSunTable& Out,
                            FString* OutWhyNot)
    {
        Out = FRsMeshSunTable();
        auto Fail = [OutWhyNot](FString Why) { if (OutWhyNot) { *OutWhyNot = MoveTemp(Why); } return false; };
        if (!Mesh) { return Fail(TEXT("no mesh")); }
        Out.Mesh = const_cast<UStaticMesh*>(Mesh);
        Out.GeometryKey = ComputeGeometryKey(Mesh);
        {
            const FFingerprint F = ReadFingerprint(Mesh);
            Out.Lod0NumIndices  = F.NumIndices;
            Out.Lod0NumVertices = F.NumVertices;
            Out.BoundsOrigin    = F.Origin;
            Out.BoundsExtent    = F.Extent;
        }

        // A MIRRORED transform (negative-determinant scale) reverses triangle winding, so the cross
        // product below comes out pointing INWARD; negating it recovers the outward normal.
        // Ref: FTransform::GetDeterminant — the sign of the scale product. NOTE: a mesh AUTHORED
        // inside-out (flipped winding under a positive-determinant transform) is NOT detected — it
        // measures 0 while rendering two-sided; nothing can tell authored winding from intent.
        const double NormalSign = (Xf.GetDeterminant() < 0.0) ? -1.0 : 1.0;

        FBinAccumulator Acc;
        FString Why;
        const bool bRead = ForEachTriangle(*Mesh, Why, [&](const FVector3f (&P)[3], const int32)
        {
            const FVector V0 = Xf.TransformPosition(FVector(P[0]));
            const FVector V1 = Xf.TransformPosition(FVector(P[1]));
            const FVector V2 = Xf.TransformPosition(FVector(P[2]));

            // UE's winding: the OUTWARD face normal is (V2-V0) x (V1-V0). Ref: the engine's own
            // GetTriangleNormal, Developer/NaniteUtilities/Public/AdaptiveTessellatorMesh.h:223 —
            // `(Edge01 ^ Edge20)`, the same product with the sign carried by Edge20.
            const FVector Cross = FVector::CrossProduct(V2 - V0, V1 - V0) * NormalSign;
            const double  Mag   = Cross.Size();
            if (Mag <= UE_DOUBLE_SMALL_NUMBER) { return; }   // degenerate triangle

            Acc.Add(FVector3f(Cross / Mag), (float)(0.5 * Mag));
            ++Out.NumTriangles;
        });
        if (!bRead) { return Fail(MoveTemp(Why)); }
        Acc.Compact(Out.BinNormals, Out.BinAreas, Out.TotalArea);
        return true;
    }

    bool BuildBoxes(const UStaticMesh* Mesh, TArray<FRsMeshBox>& Out, FString* OutWhyNot)
    {
        Out.Reset();
        auto Fail = [OutWhyNot](FString Why) { if (OutWhyNot) { *OutWhyNot = MoveTemp(Why); } return false; };
        if (!Mesh) { return Fail(TEXT("no mesh")); }
        // The slot of each triangle: a section is a run of the index buffer.
        const FStaticMeshRenderData* const Data = Mesh->GetRenderData();
        if (!Data || Data->LODResources.Num() == 0) { return Fail(TEXT("no LOD0 render data")); }
        const FStaticMeshSectionArray& Sections = Data->LODResources[0].Sections;
        TArray<bool> Holes;
        for (int32 Slot = 0; Slot < Mesh->GetStaticMaterials().Num(); ++Slot)
        {
            const UMaterialInterface* const Material = Mesh->GetMaterial(Slot);
            Holes.Add(Material && Material->IsMasked());
        }
        TArray<Mirror::FMeshTriangle> Triangles;
        FString Why;
        const bool bRead = ForEachTriangle(*Mesh, Why, [&](const FVector3f (&P)[3], const int32 FirstIndex)
        {
            Mirror::FMeshTriangle& One = Triangles.AddDefaulted_GetRef();
            for (int32 k = 0; k < 3; ++k) { One.P[k] = P[k]; }
            for (const FStaticMeshSection& Section : Sections)
            {
                if (FirstIndex < static_cast<int32>(Section.FirstIndex) || FirstIndex >= static_cast<int32>(Section.FirstIndex + 3 * Section.NumTriangles)) { continue; }
                One.Slot = Section.MaterialIndex;
                One.bHoles = Holes.IsValidIndex(One.Slot) && Holes[One.Slot];
                break;
            }
        });
        if (!bRead) { return Fail(MoveTemp(Why)); }
        Out = Mirror::FitBoxes(Triangles);
        return Out.Num() > 0 || Fail(TEXT("no triangles"));
    }
#endif // WITH_EDITOR
}
