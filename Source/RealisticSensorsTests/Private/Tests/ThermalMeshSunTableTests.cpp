// ThermalMeshSunTableTests.cpp -- the fences for ADR-0038: baked per-mesh sun-exposure tables,
// read by every build and folded under each component's world transform.
//
//   RealisticSensors.Thermal.MeshSunTableParity
//     The baked-then-transformed table (a LOCAL bake, folded by FoldTransformed) against the
//     DIRECT build of the same mesh's triangles taken through the same transform (the builder
//     run on world-space triangles -- what the runtime did before ADR-0038). Engine shapes x
//     rotations (incl. 90 deg rolls and arbitrary), uniform scales, mirrors and NON-uniform
//     scales x several sun directions. Reports the max |mean error| and max relative area error
//     per shape and transform class. Rotation / uniform scale / mirroring are exact per bin up
//     to rebinning; non-uniform scale approximates a multi-direction bin's area, and that error
//     is MEASURED here and reported (ADR-0038 Consequences), not hidden. Also states the cost of
//     one bin fold (ns), which sets the ISM fold budget (ActorNormalMaxBinFolds).
//
//   RealisticSensors.Thermal.MeshSunTableTinyScale
//     A tiny-authored mesh keeps its bins at bake, and a mesh scaled far down keeps its bins in the
//     fold: both drop thresholds are RELATIVE (review A8).
//
//   RealisticSensors.Thermal.MeshSunTableBake
//     The bake path on a small map (a one-cube fixture): collect -> build -> save (a /Temp library) -> reload from
//     disk -> a second bake reads every table FRESH; -Prune removes an entry not collected; a
//     sub-object path is removed without it (review A5/A6/A7).
//
//   RealisticSensors.Thermal.MeshSunTableExtraAssets
//     What ONE extra-asset entry of the bake names (CollectStaticMeshesFromAsset): a static mesh by
//     path; a content folder; a Blueprint (built here, in memory) through its SCS templates, its
//     Blueprint parent, an inherited-component override, a native default sub-object, an
//     AddComponent template and a child actor component. An entry that names nothing is an ERROR:
//     a bogus path, an empty folder, an asset that is neither, a Blueprint with no static mesh or
//     no compiled class, a `_C` whose stripped name is not a Blueprint.
//
//   RealisticSensors.Thermal.MeshSunTableExtraAssetsChildActors
//     The Blueprint walk through child actor classes: a chain three deep, and a CYCLE (A's child
//     is B, B's child is A) that must terminate.
//
//   RealisticSensors.Thermal.MeshSunTableExtraAssetsNestedChildActor
//     A child-actor component that is a NESTED sub-object (a native default sub-object of the
//     class default object), so the walk meets it inside its object-hash iteration: the child
//     class is reached, and it is walked AFTER the iteration — a child class with no default
//     object yet has one created by the walk, which the engine refuses inside the iteration.
//
//   RealisticSensors.Thermal.MeshSunTableBakeExtraAssets
//     The bake with FBakeOptions::ExtraAssets and -Prune, into a /Temp library: a mesh only a
//     Blueprint names (in no map, not a basic shape) gets a table and SURVIVES the prune; the same
//     prune WITHOUT the list removes it (the control). A COLLECTION error (an entry that names
//     nothing, a "map" that is not one) fails the bake with the library untouched — the table the
//     failed entry accounted for is still there and the file's bytes are unchanged.
//
//   RealisticSensors.Thermal.MeshSunTableBakeArguments
//     The commandlet's and the console command's argument parsing: `+`-joined lists, empty items
//     and quotes dropped, a repeated -Maps= / -Assets= refused, neither given refused.
//
//   RealisticSensors.Thermal.MeshSunTableMetadata
//     `thermal_stats.pattern_mean_unmeasured_meshes` travels the frame's capture-time copy -> frame metadata.
//
//   RealisticSensors.Thermal.MeshSunTableResolve
//     (b) editor on-demand: a mesh missing from the library still measures (built in memory); a
//         FRESH library entry is what gets read (a doctored fresh table changes the answer); a
//         STALE entry (wrong geometry key) is rebuilt, not used.
//     (c) packaged behaviour, simulated with the in-memory bake OFF: a mesh with no table is
//         excluded from the mean, logged as an Error ONCE per mesh, and counted
//         (GetPatternMeanUnmeasuredMeshCount -> thermal_stats.pattern_mean_unmeasured_meshes);
//         the rest of a mixed actor is still measured.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoSplash \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.MeshSunTable;Quit" \
//     -TestExit="Automation Test Queue Empty"

#include "Misc/AutomationTest.h"
#include "../TestThermalFrames.h"
#include "../TestChildActorHost.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/MeshSunTable.h"
#include "Thermal/ThermalEquilibrium.h"   // RS::Thermal::IsotropicPatternMean
#include "Components/ChildActorComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/InheritableComponentHandler.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/PlatformTime.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "Misc/Paths.h"
#include "UObject/UObjectGlobals.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Core/SensorMetadata.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "StaticMeshCompiler.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    namespace MeshSun = RS::Thermal::MeshSun;

    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FVector SunFromElevAz(double ElevDeg, double AzDeg)
    {
        const double E = FMath::DegreesToRadians(ElevDeg);
        const double A = FMath::DegreesToRadians(AzDeg);
        return FVector(FMath::Cos(E) * FMath::Cos(A), FMath::Cos(E) * FMath::Sin(A), FMath::Sin(E));
    }

    /** The baked path: LOCAL table folded under Xf, compacted — what the runtime does per component. */
    void BakedWorldTable(const FRsMeshSunTable& Local, const FTransform& Xf,
                         TArray<FVector3f>& N, TArray<float>& A, float& Total)
    {
        MeshSun::FBinAccumulator Acc;
        MeshSun::FoldTransformed(Local, Xf, Acc);
        Acc.Compact(N, A, Total);
    }

    /** Let go of an asset a test made (or loaded) in a /Temp package: without this an interactive
     *  editor keeps it for the session (RF_Standalone) under a dirty package. */
    void ReleaseScratchAsset(UObject* Asset)
    {
        if (!Asset) { return; }
        if (UPackage* Pkg = Asset->GetPackage(); Pkg && Pkg != GetTransientPackage())
        {
            ResetLoaders(Pkg);
            Pkg->SetDirtyFlag(false);
        }
        Asset->ClearFlags(RF_Standalone | RF_Public);
        Asset->MarkAsGarbage();
    }

    /** Actor Blueprints the extra-asset tests build in memory, each the main asset of its own /Temp
     *  package (never saved): an entry names one by path exactly as it would a saved Blueprint.
     *  Released for GC, and their packages marked clean, when this goes out of scope. */
    struct FScratchBlueprints
    {
        const FString Tag = FGuid::NewGuid().ToString(EGuidFormats::Digits);
        TArray<UBlueprint*> Made;   // RF_Standalone until the destructor

        ~FScratchBlueprints()
        {
            for (UBlueprint* BP : Made)
            {
                BP->ClearFlags(RF_Standalone);
                BP->GetPackage()->SetDirtyFlag(false);
            }
        }

        UBlueprint* Make(UClass* Parent, const TCHAR* BaseName)
        {
            const FString PkgName = FString::Printf(TEXT("/Temp/RealisticSensorsTests/RsMeshSunTableTests/%s_%s"), BaseName, *Tag);
            UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(
                Parent, CreatePackage(*PkgName), *FPackageName::GetShortName(PkgName), BPTYPE_Normal,
                UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
            if (BP) { Made.Add(BP); }
            return BP;
        }

        /** Add one component to the Blueprint's construction script; returns its TEMPLATE. */
        template <typename TComp>
        static TComp* AddNode(UBlueprint* BP, const TCHAR* Name)
        {
            USCS_Node* Node = BP->SimpleConstructionScript->CreateNode(TComp::StaticClass(), Name);
            BP->SimpleConstructionScript->AddNode(Node);
            return CastChecked<TComp>(Node->ComponentTemplate);
        }

        static void Compile(UBlueprint* BP)
        {
            FKismetEditorUtilities::CompileBlueprint(BP, EBlueprintCompileOptions::SkipGarbageCollection);
        }

        /** The entry a user would write: the Blueprint's package path. */
        static FString Entry(const UBlueprint* BP) { return BP->GetPackage()->GetName(); }
    };
}

// ============================================================================
// (a) PARITY
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableParityTest,
    "RealisticSensors.Thermal.MeshSunTableParity",
    TestFlags)
bool FRSThermalMeshSunTableParityTest::RunTest(const FString& Parameters)
{
    struct FShape { const TCHAR* Name; const TCHAR* Path; bool bCurved; };
    const FShape Shapes[] = {
        { TEXT("Cube"),     TEXT("/Engine/BasicShapes/Cube.Cube"),         false },
        { TEXT("Plane"),    TEXT("/Engine/BasicShapes/Plane.Plane"),       false },
        { TEXT("Sphere"),   TEXT("/Engine/BasicShapes/Sphere.Sphere"),     true  },
        { TEXT("Cone"),     TEXT("/Engine/BasicShapes/Cone.Cone"),         true  },
        { TEXT("Cylinder"), TEXT("/Engine/BasicShapes/Cylinder.Cylinder"), true  },
    };

    // Transform classes. "exact" = rotation, uniform scale, uniform mirror: the fold is exact per
    // bin, so the only difference from the direct build is REBINNING (a local bin's mean direction
    // lands in one world bin where its triangles might have split over two), i.e. the Jensen bias
    // moving between bins. "nonuniform" is the stated approximation.
    enum class EClass : uint8 { Exact, NonUniform };
    struct FXf { EClass Class; const TCHAR* Label; FRotator Rot; FVector Scale; };
    const FXf Xfs[] = {
        { EClass::Exact,      TEXT("identity"),            FRotator(0, 0, 0),              FVector(1.0) },
        { EClass::Exact,      TEXT("roll 90"),             FRotator(0, 0, 90),             FVector(1.0) },
        { EClass::Exact,      TEXT("pitch 90"),            FRotator(90, 0, 0),             FVector(1.0) },
        { EClass::Exact,      TEXT("yaw 90 roll 90"),      FRotator(0, 90, 90),            FVector(1.0) },
        { EClass::Exact,      TEXT("arbitrary A"),         FRotator(23.7, 41.3, -67.9),    FVector(1.0) },
        { EClass::Exact,      TEXT("arbitrary B"),         FRotator(-61.2, 117.5, 33.3),   FVector(1.0) },
        { EClass::Exact,      TEXT("uniform 0.5 arb A"),   FRotator(23.7, 41.3, -67.9),    FVector(0.5) },
        { EClass::Exact,      TEXT("uniform 3 roll 90"),   FRotator(0, 0, 90),             FVector(3.0) },
        { EClass::Exact,      TEXT("mirror (-2,2,2) arb"), FRotator(12, -40, 75),          FVector(-2, 2, 2) },
        { EClass::NonUniform, TEXT("(2,1,1)"),             FRotator(0, 0, 0),              FVector(2, 1, 1) },
        { EClass::NonUniform, TEXT("(1,0.5,3) roll 90"),   FRotator(0, 0, 90),             FVector(1, 0.5, 3) },
        { EClass::NonUniform, TEXT("(4,1,0.25) arb A"),    FRotator(23.7, 41.3, -67.9),    FVector(4, 1, 0.25) },
        { EClass::NonUniform, TEXT("(1,1,5) arb B"),       FRotator(-61.2, 117.5, 33.3),   FVector(1, 1, 5) },
        { EClass::NonUniform, TEXT("(0.2,1,1) yaw 45"),    FRotator(0, 45, 0),             FVector(0.2, 1, 1) },
        { EClass::NonUniform, TEXT("mirror (-1,2,0.5)"),   FRotator(30, 20, 10),           FVector(-1, 2, 0.5) },
        // A ZERO scale axis (review A9): the fold must take the builder's determinant sign (+1 at
        // det 0), not a per-axis sign — at (0,-1,1) the two disagree on the +-X faces. On a CLOSED
        // mesh the swap is invisible (a closed surface projects equal area from both sides: the
        // cube/sphere/cone/cylinder rows pass either way); the OPEN plane under (1,-1,0) is the row
        // that can fail — the builder sends its normal to -Z, a per-axis sign to +Z (seen red).
        { EClass::NonUniform, TEXT("zero axis (0,-1,1)"),  FRotator(0, 0, 0),              FVector(0, -1, 1) },
        { EClass::NonUniform, TEXT("zero axis (0,-1,1) arb"), FRotator(23.7, 41.3, -67.9), FVector(0, -1, 1) },
        { EClass::NonUniform, TEXT("zero axis (1,-1,0)"),  FRotator(0, 0, 0),              FVector(1, -1, 0) },
    };

    const FVector Suns[] = {
        SunFromElevAz(30.0, 0.0),     // the MeshPatternMean fence's sun
        SunFromElevAz(90.0, 0.0),     // zenith
        SunFromElevAz(10.0, 130.0),   // low, oblique
        SunFromElevAz(55.0, 250.0),
        SunFromElevAz(-20.0, 40.0),   // below the horizon: exercises the lower-hemisphere normals
    };

    double WorstExactFlat = 0.0, WorstExactCurved = 0.0, WorstNonUniform = 0.0, WorstNonUniformArea = 0.0;
    for (const FShape& Shape : Shapes)
    {
        const UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, Shape.Path);
        if (!Mesh)
        {
            AddError(FString::Printf(TEXT("could not load %s"), Shape.Path));
            continue;
        }
        FRsMeshSunTable Local;
        FString WhyNot;
        if (!MeshSun::BuildFromTriangles(Mesh, FTransform::Identity, Local, &WhyNot))
        {
            AddError(FString::Printf(TEXT("%s: local bake failed: %s"), Shape.Name, *WhyNot));
            continue;
        }

        for (const EClass Class : { EClass::Exact, EClass::NonUniform })
        {
            double MaxMeanErr = 0.0, MaxAreaRel = 0.0;
            FString WorstAt;
            for (const FXf& X : Xfs)
            {
                if (X.Class != Class) { continue; }
                const FTransform Xf(X.Rot.Quaternion(), FVector(123.0, -45.0, 6.0), X.Scale);

                FRsMeshSunTable Direct;
                if (!MeshSun::BuildFromTriangles(Mesh, Xf, Direct, &WhyNot))
                {
                    AddError(FString::Printf(TEXT("%s %s: direct build failed: %s"), Shape.Name, X.Label, *WhyNot));
                    continue;
                }
                TArray<FVector3f> BN; TArray<float> BA; float BTotal = 0.0f;
                BakedWorldTable(Local, Xf, BN, BA, BTotal);

                const double AreaRel = FMath::Abs((double)BTotal - (double)Direct.TotalArea)
                                     / FMath::Max(1e-6, (double)Direct.TotalArea);
                MaxAreaRel = FMath::Max(MaxAreaRel, AreaRel);
                for (const FVector& Sun : Suns)
                {
                    const double MB = MeshSun::MeanOver(BN, BA, BTotal, Sun);
                    const double MD = MeshSun::MeanOver(Direct.BinNormals, Direct.BinAreas, Direct.TotalArea, Sun);
                    const double Err = FMath::Abs(MB - MD);
                    if (Err > MaxMeanErr)
                    {
                        MaxMeanErr = Err;
                        WorstAt = FString::Printf(TEXT("%s, sun (%.3f,%.3f,%.3f): baked %.6f direct %.6f"),
                                                  X.Label, Sun.X, Sun.Y, Sun.Z, MB, MD);
                    }
                }
            }
            const TCHAR* ClassName = (Class == EClass::Exact) ? TEXT("rotation/uniform/mirror") : TEXT("NON-UNIFORM");
            AddInfo(FString::Printf(
                TEXT("[parity] %-8s %-24s max |mean err| %.2e   max area rel err %.2e   (worst: %s)"),
                Shape.Name, ClassName, MaxMeanErr, MaxAreaRel, *WorstAt));

            if (Class == EClass::Exact)
            {
                (Shape.bCurved ? WorstExactCurved : WorstExactFlat) =
                    FMath::Max(Shape.bCurved ? WorstExactCurved : WorstExactFlat, MaxMeanErr);
                // Area is exact per bin under these transforms (|det| * |S^-1 n| = s^2 for every n).
                TestTrue(FString::Printf(TEXT("[parity] %s rotation/uniform/mirror: total area matches (rel %.2e)"),
                                         Shape.Name, MaxAreaRel), MaxAreaRel <= 1e-4);
                // Flat shapes: exact (a flat face is one direction; rebinning cannot mix it) —
                // measured 6e-8. Curved: rebinning moves the Jensen bias between bins — measured
                // 5.2e-5 (sphere, 2026-09-29). 1e-3 for both: the plane/cube analytic fences'
                // tolerance, 20x the curved measurement, and 10x tighter than the sphere's analytic
                // 0.01 (which covers tessellation, not this fold).
                const double Tol = 1e-3;
                TestTrue(FString::Printf(TEXT("[parity] %s rotation/uniform/mirror: max |mean err| %.2e <= %.0e"),
                                         Shape.Name, MaxMeanErr, Tol), MaxMeanErr <= Tol);
            }
            else
            {
                WorstNonUniform = FMath::Max(WorstNonUniform, MaxMeanErr);
                WorstNonUniformArea = FMath::Max(WorstNonUniformArea, MaxAreaRel);
                // The stated approximation — measured 1.8e-4 worst (sphere, mirror (-1,2,0.5);
                // area rel 1.2e-4), 2026-09-29, ADR-0038 Consequences. Fenced at the same 1e-3 so a
                // fold regression cannot hide inside the approximation; an error past it goes to the
                // owner (ADR-0038: per-scale baking is the fallback).
                TestTrue(FString::Printf(TEXT("[parity] %s NON-UNIFORM: max |mean err| %.2e <= 1e-3"),
                                         Shape.Name, MaxMeanErr), MaxMeanErr <= 1e-3);
            }
        }
    }
    AddInfo(FString::Printf(
        TEXT("[parity] SUMMARY max |mean err|: flat rot/uniform/mirror %.2e, curved rot/uniform/mirror %.2e, "
             "NON-UNIFORM %.2e (area rel %.2e)"),
        WorstExactFlat, WorstExactCurved, WorstNonUniform, WorstNonUniformArea));

    // ---- Cost of one bin fold (sets ActorNormalMaxBinFolds) ------------------------------------
    if (const UStaticMesh* Sphere = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere")))
    {
        FRsMeshSunTable Local;
        if (MeshSun::BuildFromTriangles(Sphere, FTransform::Identity, Local))
        {
            constexpr int32 NumXf = 4000;
            TArray<FTransform> Xfs2;
            Xfs2.Reserve(NumXf);
            FRandomStream Rng(38);
            for (int32 i = 0; i < NumXf; ++i)
            {
                Xfs2.Add(FTransform(FRotator(Rng.FRandRange(-90, 90), Rng.FRandRange(-180, 180), Rng.FRandRange(-180, 180)).Quaternion(),
                                    FVector::ZeroVector,
                                    FVector(Rng.FRandRange(0.5, 2.0), Rng.FRandRange(0.5, 2.0), Rng.FRandRange(0.5, 2.0))));
            }
            MeshSun::FBinAccumulator Acc;
            const double T0 = FPlatformTime::Seconds();
            for (const FTransform& Xf : Xfs2) { MeshSun::FoldTransformed(Local, Xf, Acc); }
            const double Sec = FPlatformTime::Seconds() - T0;
            const double Folds = (double)NumXf * (double)Local.BinNormals.Num();
            AddInfo(FString::Printf(
                TEXT("[parity] fold cost: %d transforms x %d sphere bins = %.0f bin folds in %.1f ms -> %.1f ns/fold "
                     "(4M folds ~ %.0f ms)"),
                NumXf, Local.BinNormals.Num(), Folds, Sec * 1000.0, Sec * 1e9 / Folds, Sec / Folds * 4e6 * 1000.0));
        }
    }
    return true;
}

// ============================================================================
// (b) editor on-demand + (c) packaged behaviour (simulated)
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableResolveTest,
    "RealisticSensors.Thermal.MeshSunTableResolve",
    TestFlags)
bool FRSThermalMeshSunTableResolveTest::RunTest(const FString& Parameters)
{
    // Whatever happens below, leave the process-wide resolver as a real editor run has it.
    ON_SCOPE_EXIT
    {
        MeshSun::SetInMemoryBakeEnabledForTest(true);
        MeshSun::SetLibraryOverrideForTest(nullptr);
    };

    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys)
    {
        AddError(TEXT("no UThermalWorldSubsystem on the test world"));
        return false;
    }

    const double S = FMath::Sin(FMath::DegreesToRadians(30.0));
    const double C = FMath::Cos(FMath::DegreesToRadians(30.0));
    const FVector SunDirToward(C, 0.0, S);

    UStaticMesh* Cube  = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    UStaticMesh* Plane = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Plane.Plane"));
    UStaticMesh* Cone  = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cone.Cone"));
    if (!Cube || !Plane || !Cone)
    {
        AddError(TEXT("could not load the engine basic shapes"));
        return false;
    }

    auto SpawnMesh = [this, &Fx](UStaticMesh* Mesh) -> AStaticMeshActor*
    {
        AStaticMeshActor* Actor = Fx.World->SpawnActor<AStaticMeshActor>(FVector::ZeroVector, FRotator::ZeroRotator);
        if (!Actor) { AddError(TEXT("spawn failed")); return nullptr; }
        UStaticMeshComponent* SMC = Actor->GetStaticMeshComponent();
        SMC->SetMobility(EComponentMobility::Movable);   // before SetStaticMesh: see MeshPatternMean
        SMC->SetStaticMesh(Mesh);
        if (SMC->GetStaticMesh() != Mesh) { AddError(TEXT("SetStaticMesh did not stick")); return nullptr; }
        return Actor;
    };
    auto Mean = [Subsys, &SunDirToward](AActor* A, bool& bMeasured) -> double
    {
        return (double)Subsys->ComputeActorSunPatternMean(A, SunDirToward, &bMeasured);
    };
    auto TrueMean = [this, &SunDirToward](const UStaticMesh* Mesh) -> double
    {
        FRsMeshSunTable T;
        if (!MeshSun::BuildFromTriangles(Mesh, FTransform::Identity, T)) { AddError(TEXT("builder failed")); }
        return MeshSun::MeanOver(T.BinNormals, T.BinAreas, T.TotalArea, SunDirToward);
    };
    auto Flipped = [](FRsMeshSunTable T) -> FRsMeshSunTable
    {
        for (FVector3f& N : T.BinNormals) { N = -N; }
        return T;
    };

    // ---- (b0) the CONFIGURED library, when this project has baked one -------------------------
    // The bake runs in a commandlet process; this runs in the editor. A table the bake just wrote
    // must read as FRESH here, or every editor run silently rebakes everything in memory (and the
    // staleness key is not the stable identity ADR-0038 needs). Skipped, and said so, when the
    // project has no library or the library lacks the cube.
    MeshSun::SetLibraryOverrideForTest(nullptr);
    {
        const MeshSun::FResolved R = MeshSun::Resolve(Cube);
        if (R.Source == MeshSun::ESource::Library)
        {
            AddInfo(FString::Printf(TEXT("(b0) the configured library %s holds a FRESH cube table (bake and "
                                         "editor agree on the geometry key)."),
                                    *MeshSun::GetConfiguredLibraryPath().ToString()));
        }
        else
        {
            const FSoftObjectPath LibPath = MeshSun::GetConfiguredLibraryPath();
            const URsMeshSunTableLibrary* Lib = FPackageName::DoesPackageExist(LibPath.GetLongPackageName())
                ? Cast<URsMeshSunTableLibrary>(LibPath.TryLoad()) : nullptr;
            const bool bHasCube = Lib && Lib->Tables.ContainsByPredicate(
                [Cube](const FRsMeshSunTable& T) { return T.Mesh.ToSoftObjectPath() == FSoftObjectPath(Cube); });
            if (bHasCube)
            {
                AddError(TEXT("(b0) the configured library HAS a cube table but it resolved as not fresh -- "
                              "the bake's geometry key does not match this process's (ADR-0038 staleness key)."));
            }
            else
            {
                AddInfo(TEXT("(b0) skipped: no configured library with a cube table in this project."));
            }
        }
    }

    // ---- (b1) MISSING from the library -> baked in memory, and it measures -------------------
    TStrongObjectPtr<URsMeshSunTableLibrary> Empty(NewObject<URsMeshSunTableLibrary>(GetTransientPackage()));
    MeshSun::SetLibraryOverrideForTest(Empty.Get());
    {
        const int32 Bakes0 = MeshSun::GetInMemoryBakeCount();
        const MeshSun::FResolved R = MeshSun::Resolve(Cube);
        TestTrue(TEXT("(b) missing: the table exists"), R.Table.IsValid());
        TestTrue(TEXT("(b) missing: it was BAKED IN MEMORY"), R.Source == MeshSun::ESource::BakedInMemory);
        TestEqual(TEXT("(b) missing: exactly one in-memory bake"), MeshSun::GetInMemoryBakeCount(), Bakes0 + 1);
        MeshSun::Resolve(Cube);
        TestEqual(TEXT("(b) missing: a second resolve is cached (no second bake)"),
                  MeshSun::GetInMemoryBakeCount(), Bakes0 + 1);

        if (AStaticMeshActor* A = SpawnMesh(Cube))
        {
            bool bMeasured = false;
            const double M = Mean(A, bMeasured);
            TestTrue(TEXT("(b) missing: the cube actor IS measured"), bMeasured);
            TestNearlyEqual(TEXT("(b) missing: cube mean == (sin+cos)/6"), M, (S + C) / 6.0, 1e-3);
        }
    }

    // ---- (b2) a FRESH library entry is what gets read ------------------------------------------
    // Doctored on purpose: the plane's normals flipped DOWN under its true geometry key. If the
    // library were ignored (everything baked in memory) the mean would be sin(elev) = 0.5; read
    // from the library it is 0.
    // ---- (b3) a STALE entry is rebuilt, not used -----------------------------------------------
    // The cone's table, doctored the same way, under a WRONG geometry key: the true mean must come
    // back, from an in-memory bake.
    TStrongObjectPtr<URsMeshSunTableLibrary> Doctored(NewObject<URsMeshSunTableLibrary>(GetTransientPackage()));
    {
        FRsMeshSunTable PlaneT, ConeT;
        MeshSun::BuildFromTriangles(Plane, FTransform::Identity, PlaneT);
        MeshSun::BuildFromTriangles(Cone, FTransform::Identity, ConeT);
        TestTrue(TEXT("(b) the plane has a geometry key (the staleness test needs one)"), PlaneT.GeometryKey != 0);
        FRsMeshSunTable StaleCone = Flipped(ConeT);
        StaleCone.GeometryKey ^= 0x5A5A5A5Aull;
        Doctored->Tables.Add(Flipped(PlaneT));
        Doctored->Tables.Add(StaleCone);
    }
    MeshSun::SetLibraryOverrideForTest(Doctored.Get());
    {
        const int32 Bakes0 = MeshSun::GetInMemoryBakeCount();
        const MeshSun::FResolved RP = MeshSun::Resolve(Plane);
        TestTrue(TEXT("(b) fresh: the plane resolves from the LIBRARY"), RP.Source == MeshSun::ESource::Library);
        TestEqual(TEXT("(b) fresh: no in-memory bake for it"), MeshSun::GetInMemoryBakeCount(), Bakes0);
        if (AStaticMeshActor* A = SpawnMesh(Plane))
        {
            bool bMeasured = false;
            const double M = Mean(A, bMeasured);
            TestTrue(TEXT("(b) fresh: measured"), bMeasured);
            TestNearlyEqual(TEXT("(b) fresh: the DOCTORED library table was read (mean 0, not sin(elev))"), M, 0.0, 1e-6);
        }

        const MeshSun::FResolved RC = MeshSun::Resolve(Cone);
        TestTrue(TEXT("(b) stale: the cone was REBUILT in memory"), RC.Source == MeshSun::ESource::BakedInMemory);
        TestEqual(TEXT("(b) stale: exactly one in-memory bake"), MeshSun::GetInMemoryBakeCount(), Bakes0 + 1);
        if (AStaticMeshActor* A = SpawnMesh(Cone))
        {
            bool bMeasured = false;
            const double M = Mean(A, bMeasured);
            TestTrue(TEXT("(b) stale: measured"), bMeasured);
            TestNearlyEqual(TEXT("(b) stale: the cone reads its TRUE mean (the stale doctored table was not used)"),
                            M, TrueMean(Cone), 1e-6);
            TestTrue(TEXT("(b) stale: ...which is not the doctored 0"), M > 0.05);
        }
    }

    // ---- (c) PACKAGED, simulated: no in-memory bake --------------------------------------------
    // Library: the plane (fresh, true) and the cone (STALE). The cube is absent.
    TStrongObjectPtr<URsMeshSunTableLibrary> Packaged(NewObject<URsMeshSunTableLibrary>(GetTransientPackage()));
    {
        FRsMeshSunTable PlaneT, ConeT;
        MeshSun::BuildFromTriangles(Plane, FTransform::Identity, PlaneT);
        MeshSun::BuildFromTriangles(Cone, FTransform::Identity, ConeT);
        ConeT.GeometryKey ^= 0x5A5A5A5Aull;
        MeshSun::BuildBoxes(Plane, PlaneT.Boxes);
        PlaneT.Boxes.Last().Solid = FVector3f(0.123f);   // to know them by
        Packaged->Tables.Add(PlaneT);
        Packaged->Tables.Add(ConeT);
    }
    MeshSun::SetLibraryOverrideForTest(Packaged.Get());
    MeshSun::SetInMemoryBakeEnabledForTest(false);
    {
        // What a mirror shows of a mesh: the table's boxes; without them its collision shapes or bounds, and one Warning a mesh.
        AddExpectedMessagePlain(TEXT("1 mesh(es) have no baked boxes for the mirrors, the first /Engine/BasicShapes/Cube.Cube"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        const TSharedPtr<const TArray<FRsMeshBox>> Stored = MeshSun::ResolveBoxes(Plane);
        TestTrue(TEXT("(c) the plane's boxes are the library's"), Stored && Stored->Last().Solid.X == 0.123f);
        TestTrue(TEXT("(c) the cube, in no library, still has boxes"), MeshSun::ResolveBoxes(Cube) && MeshSun::ResolveBoxes(Cube)->Num() == 2);
    }
    {
        const int32 Unmeasured0 = Subsys->GetPatternMeanUnmeasuredMeshCount();
        TestEqual(TEXT("(c) nothing unmeasured before"), Unmeasured0, 0);
        const int32 Bakes0 = MeshSun::GetInMemoryBakeCount();

        // ONE Error for the cube however many actors carry it; ONE for the stale cone.
        AddExpectedErrorPlain(TEXT("Cube.Cube: no baked sun-exposure table"), EAutomationExpectedErrorFlags::Contains, 1);
        AddExpectedErrorPlain(TEXT("Cone.Cone: the baked table is STALE"), EAutomationExpectedErrorFlags::Contains, 1);

        AStaticMeshActor* CubeA = SpawnMesh(Cube);
        AStaticMeshActor* CubeB = SpawnMesh(Cube);
        if (!CubeA || !CubeB) { return false; }
        bool bMeasured = true;
        const double MA = Mean(CubeA, bMeasured);
        TestFalse(TEXT("(c) missing cube: NOT measured"), bMeasured);
        TestNearlyEqual(TEXT("(c) missing cube: the isotropic 0.25"), MA, (double)RS::Thermal::IsotropicPatternMean, 1e-6);
        TestEqual(TEXT("(c) missing cube: counted"), Subsys->GetPatternMeanUnmeasuredMeshCount(), 1);
        bMeasured = true;
        Mean(CubeB, bMeasured);
        TestFalse(TEXT("(c) second cube actor: NOT measured"), bMeasured);
        TestEqual(TEXT("(c) second cube actor: still ONE unmeasured mesh (per mesh, not per actor)"),
                  Subsys->GetPatternMeanUnmeasuredMeshCount(), 1);
        TestEqual(TEXT("(c) no in-memory bake happened"), MeshSun::GetInMemoryBakeCount(), Bakes0);

        // MIXED: a plane (tabled) plus a cube (not) -> measured over the plane ALONE.
        if (AStaticMeshActor* Mixed = SpawnMesh(Plane))
        {
            UStaticMeshComponent* Extra = NewObject<UStaticMeshComponent>(Mixed, TEXT("UntabledCube"));
            Extra->SetupAttachment(Mixed->GetRootComponent());
            Extra->SetMobility(EComponentMobility::Movable);
            Extra->RegisterComponent();
            Extra->SetStaticMesh(Cube);
            bMeasured = false;
            const double MM = Mean(Mixed, bMeasured);
            TestTrue(TEXT("(c) mixed plane+cube: measured"), bMeasured);
            TestNearlyEqual(TEXT("(c) mixed plane+cube: the mean is the plane's alone, sin(elev)"), MM, S, 1e-3);
        }

        // STALE with no way to rebake -> excluded like a missing one.
        if (AStaticMeshActor* ConeA = SpawnMesh(Cone))
        {
            bMeasured = true;
            Mean(ConeA, bMeasured);
            TestFalse(TEXT("(c) stale cone: NOT measured (a stale table is never used)"), bMeasured);
        }
        TestEqual(TEXT("(c) two unmeasured meshes now (cube, cone)"), Subsys->GetPatternMeanUnmeasuredMeshCount(), 2);
    }
    // ---- (d) the render data is REBUILT with new geometry -> the table is rebuilt (review A2) -------
    // A private copy of the cube, rebuilt with BuildScale3D (2,1,1): a real FStaticMeshRenderData
    // rebuild whose derived-data key and geometry both change. The resolver recomputes the key at
    // every lookup, so the actor's mean must follow the new geometry — (sin+cos)/6 -> (cos+2sin)/10 —
    // whether or not the rebuilt render data reuses the old one's address.
    MeshSun::SetInMemoryBakeEnabledForTest(true);
    MeshSun::SetLibraryOverrideForTest(Empty.Get());
    {
        UStaticMesh* Dup = DuplicateObject<UStaticMesh>(Cube, GetTransientPackage(),
            MakeUniqueObjectName(GetTransientPackage(), UStaticMesh::StaticClass(), TEXT("RsSunTableTestCube")));
        TStrongObjectPtr<UStaticMesh> KeepDup(Dup);
        Dup->Build(/*bInSilent*/ true);
        FStaticMeshCompilingManager::Get().FinishCompilation({ Dup });
        const uint64 Key0 = MeshSun::ComputeGeometryKey(Dup);
        AStaticMeshActor* A = SpawnMesh(Dup);
        if (!A) { return false; }
        bool bMeasured = false;
        TestNearlyEqual(TEXT("(d) the copied cube measures (sin+cos)/6"), Mean(A, bMeasured), (S + C) / 6.0, 1e-3);
        const int32 Bakes0 = MeshSun::GetInMemoryBakeCount();

        Dup->GetSourceModel(0).BuildSettings.BuildScale3D = FVector(2.0, 1.0, 1.0);
        Dup->Build(/*bInSilent*/ true);
        FStaticMeshCompilingManager::Get().FinishCompilation({ Dup });
        TestTrue(TEXT("(d) the rebuild changed the geometry key"), MeshSun::ComputeGeometryKey(Dup) != Key0);
        const double After = Mean(A, bMeasured);
        TestTrue(TEXT("(d) measured after the rebuild"), bMeasured);
        TestNearlyEqual(TEXT("(d) after the rebuild the mean follows the NEW geometry, (cos+2sin)/10"),
                        After, (C + 2.0 * S) / 10.0, 1e-3);
        TestEqual(TEXT("(d) exactly one in-memory rebake for the rebuilt mesh"), MeshSun::GetInMemoryBakeCount(), Bakes0 + 1);
    }

    // ---- (e) a doctored FINGERPRINT is stale in every build (review A3) ----------------------------
    // The key is left TRUE; only the LOD0 index count is off — the check a packaged build (no key)
    // relies on. Editor: rebuilt in memory. Packaged (bake off): excluded + Error + counted.
    {
        FRsMeshSunTable PlaneT;
        MeshSun::BuildFromTriangles(Plane, FTransform::Identity, PlaneT);
        TestTrue(TEXT("(e) the bake recorded a fingerprint"),
                 PlaneT.Lod0NumIndices > 0 && PlaneT.Lod0NumVertices > 0 && !PlaneT.BoundsExtent.IsNearlyZero());
        FRsMeshSunTable BadPrint = Flipped(PlaneT);   // flipped: reading it would give 0, not sin(elev)
        BadPrint.Lod0NumIndices += 3;
        TStrongObjectPtr<URsMeshSunTableLibrary> FpLib(NewObject<URsMeshSunTableLibrary>(GetTransientPackage()));
        FpLib->Tables.Add(BadPrint);

        MeshSun::SetLibraryOverrideForTest(FpLib.Get());
        const MeshSun::FResolved RE = MeshSun::Resolve(Plane);
        TestTrue(TEXT("(e) editor: a fingerprint mismatch is rebuilt in memory"), RE.Source == MeshSun::ESource::BakedInMemory);

        MeshSun::SetInMemoryBakeEnabledForTest(false);
        MeshSun::SetLibraryOverrideForTest(FpLib.Get());
        const MeshSun::FResolved RP = MeshSun::Resolve(Plane);
        TestTrue(TEXT("(e) packaged: a fingerprint mismatch is Missing, never used"), RP.Source == MeshSun::ESource::Missing);
        TestTrue(TEXT("(e) packaged: the detail names the stale fingerprint"),
                 RP.Detail.Contains(TEXT("STALE")) && RP.Detail.Contains(TEXT("LOD0 indices")));
        const int32 Before = Subsys->GetPatternMeanUnmeasuredMeshCount();
        AddExpectedErrorPlain(TEXT("Plane.Plane: the baked table is STALE"), EAutomationExpectedErrorFlags::Contains, 1);
        if (AStaticMeshActor* PA = SpawnMesh(Plane))
        {
            bool bMeasured = true;
            Mean(PA, bMeasured);
            TestFalse(TEXT("(e) packaged: the plane is NOT measured"), bMeasured);
        }
        TestEqual(TEXT("(e) packaged: counted"), Subsys->GetPatternMeanUnmeasuredMeshCount(), Before + 1);
        MeshSun::SetInMemoryBakeEnabledForTest(true);
    }

    // ---- (f0) the classifier: what counts as a GENERATED mesh -----------------------------------------
    {
        UPackage* ActorPkg = CreatePackage(TEXT("/Temp/__ExternalActors__/RsMeshSunTest/3/6R/5NQKAXW4XI13S5U5TK0OZM"));
        UStaticMesh* Hlod = DuplicateObject<UStaticMesh>(Cube, ActorPkg, TEXT("StaticMesh_HLOD0_Instancing_0"));
        TestTrue(TEXT("(f0) a top-level mesh of an __ExternalActors__ package is generated (M_Default's HLOD meshes)"),
                 MeshSun::IsGeneratedSubObjectMesh(Hlod));
        UPackage* AssetPkg = CreatePackage(TEXT("/Temp/RsMeshSunTest/SM_Named"));
        TestTrue(TEXT("(f0) a mesh named unlike its package is generated (not the package's main asset)"),
                 MeshSun::IsGeneratedSubObjectMesh(DuplicateObject<UStaticMesh>(Cube, AssetPkg, TEXT("SomethingElse"))));
        TestFalse(TEXT("(f0) a mesh that IS its package's asset is not"),
                  MeshSun::IsGeneratedSubObjectMesh(DuplicateObject<UStaticMesh>(Cube, AssetPkg, TEXT("SM_Named"))));
        TestFalse(TEXT("(f0) a runtime (transient-package) mesh is not"),
                  MeshSun::IsGeneratedSubObjectMesh(DuplicateObject<UStaticMesh>(Cube, GetTransientPackage())));
    }

    // ---- (f) a GENERATED sub-object mesh is excluded by design, in every build (review A5) ----------
    // A cube copy outered to an ACTOR (as a landscape's Nanite mesh is): never baked, never folded,
    // no Error, not counted as unmeasured — with the in-memory bake on (editor) AND off (packaged).
    for (const bool bBakeOn : { true, false })
    {
        MeshSun::SetInMemoryBakeEnabledForTest(bBakeOn);
        MeshSun::SetLibraryOverrideForTest(Empty.Get());
        const TCHAR* Mode = bBakeOn ? TEXT("bake on") : TEXT("bake off");
        AActor* Host = Fx.World->SpawnActor<AActor>();
        if (!Host) { AddError(TEXT("(f) spawn failed")); return false; }
        UStaticMesh* Sub = DuplicateObject<UStaticMesh>(Cube, Host);
        TestTrue(TEXT("(f) the copy is a generated sub-object"), MeshSun::IsGeneratedSubObjectMesh(Sub));
        TestTrue(TEXT("(f) ...and the engine cube is not"), !MeshSun::IsGeneratedSubObjectMesh(Cube));
        TestTrue(FString::Printf(TEXT("(f) %s: it resolves as excluded by design"), Mode),
                 MeshSun::Resolve(Sub).Source == MeshSun::ESource::ExcludedByDesign);
        UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(Host, TEXT("GeneratedMesh"));
        Host->SetRootComponent(Comp);
        Comp->SetMobility(EComponentMobility::Movable);
        Comp->RegisterComponent();
        Comp->SetStaticMesh(Sub);
        const int32 Before = Subsys->GetPatternMeanUnmeasuredMeshCount();
        const int32 Bakes0 = MeshSun::GetInMemoryBakeCount();
        bool bMeasured = true;
        const double M = Mean(Host, bMeasured);
        TestFalse(FString::Printf(TEXT("(f) %s: an actor of generated meshes only is not measured"), Mode), bMeasured);
        TestNearlyEqual(FString::Printf(TEXT("(f) %s: the isotropic 0.25"), Mode), M, (double)RS::Thermal::IsotropicPatternMean, 1e-6);
        TestEqual(FString::Printf(TEXT("(f) %s: NOT counted as unmeasured (no Error)"), Mode),
                  Subsys->GetPatternMeanUnmeasuredMeshCount(), Before);
        TestEqual(FString::Printf(TEXT("(f) %s: never baked"), Mode), MeshSun::GetInMemoryBakeCount(), Bakes0);
    }
    return true;
}

// ============================================================================
// A8: relative drop thresholds
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableTinyScaleTest,
    "RealisticSensors.Thermal.MeshSunTableTinyScale",
    TestFlags)
bool FRSThermalMeshSunTableTinyScaleTest::RunTest(const FString& Parameters)
{
    // A tiny-authored face (area 1e-10 cm^2): its area-weighted normal sum is 1e-10 long, which an
    // absolute GetSafeNormal() tolerance (squared length vs 1e-8) threw away.
    {
        MeshSun::FBinAccumulator Acc;
        Acc.Add(FVector3f(0, 0, 1), 1e-10f);
        TArray<FVector3f> N; TArray<float> A; float Total = 0.0f;
        Acc.Compact(N, A, Total);
        TestEqual(TEXT("tiny-authored face: its bin survives compaction"), N.Num(), 1);
    }
    // A unit table folded under a uniform scale 1e-5: the cofactor is 1e-10, which an absolute
    // epsilon (1e-8) dropped as "flattened"; relative to the largest cofactor it is a normal mesh.
    {
        FRsMeshSunTable Local;
        Local.BinNormals = { FVector3f(0, 0, 1), FVector3f(1, 0, 0) };
        Local.BinAreas = { 1.0f, 2.0f };
        Local.TotalArea = 3.0f;
        MeshSun::FBinAccumulator Acc;
        MeshSun::FoldTransformed(Local, FTransform(FQuat::Identity, FVector::ZeroVector, FVector(1e-5)), Acc);
        TArray<FVector3f> N; TArray<float> A; float Total = 0.0f;
        Acc.Compact(N, A, Total);
        TestEqual(TEXT("scaled far down: both bins survive the fold"), N.Num(), 2);
        TestNearlyEqual(TEXT("scaled far down: the area scales by s^2"), (double)Total, 3.0e-10, 1e-14);
    }
    return true;
}

// ============================================================================
// A6/A7: the bake path on a small map
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableBakeTest,
    "RealisticSensors.Thermal.MeshSunTableBake",
    TestFlags)
bool FRSThermalMeshSunTableBakeTest::RunTest(const FString& Parameters)
{
    TArray<UObject*> Scratch;   // the libraries this test leaves in memory (RF_Standalone until released)
    ON_SCOPE_EXIT
    {
        MeshSun::SetLibraryOverrideForTest(nullptr);
        for (UObject* Asset : Scratch) { ReleaseScratchAsset(Asset); }
    };
    // One StaticMeshActor with /Engine/BasicShapes/Cube: the smallest map that keeps the asserts below
    // (the stage map S12 it used to bake left the plugin, testbed 2.2c).
    const FString Map = TEXT("/RealisticSensors/Tests/MeshSun/MeshSunFixture");
    const FString PkgName = FString::Printf(TEXT("/Temp/RealisticSensorsTests/RsMeshSunTableTests/RS_MeshSunTables_%s"),
                                            *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FString AssetName = FPackageName::GetShortName(PkgName);
    MeshSun::FBakeOptions Opt;
    Opt.LibraryPath = FSoftObjectPath(PkgName + TEXT(".") + AssetName);
    Opt.bPrune = true;
    const FString File = FPackageName::LongPackageNameToFilename(PkgName, FPackageName::GetAssetPackageExtension());
    ON_SCOPE_EXIT { IFileManager::Get().Delete(*File, false, true, true); };

    // 1. collect -> build -> save
    MeshSun::FBakeReport R1;
    FString Summary;
    const bool bOk1 = MeshSun::BakeMapsAndSave({ Map }, nullptr, Opt, R1, Summary);
    AddInfo(Summary);
    TestTrue(TEXT("bake 1 succeeded"), bOk1);
    TestTrue(TEXT("bake 1 built every collected mesh (a new library)"), R1.MeshesSeen > 0 && R1.Built == R1.MeshesSeen);
    TestTrue(TEXT("bake 1 SAVED the library file"), IFileManager::Get().FileSize(*File) > 0);

    // 2. reload FROM DISK: move the in-memory package aside, then load the path again.
    URsMeshSunTableLibrary* Saved = Cast<URsMeshSunTableLibrary>(Opt.LibraryPath.ResolveObject());
    if (!TestNotNull(TEXT("the saved library is in memory"), Saved)) { return false; }
    Scratch.Add(Saved);
    const int32 NumSaved = Saved->Tables.Num();
    UPackage* OldPkg = Saved->GetPackage();
    ResetLoaders(OldPkg);
    OldPkg->Rename(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("RsMeshSunTest_Aside")).ToString(),
                   nullptr, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
    URsMeshSunTableLibrary* Reloaded = LoadObject<URsMeshSunTableLibrary>(nullptr, *Opt.LibraryPath.ToString());
    if (!TestNotNull(TEXT("the library reloads from disk"), Reloaded)) { return false; }
    Scratch.Add(Reloaded);
    TestTrue(TEXT("...as a NEW object (read from the file, not the one in memory)"), Reloaded != Saved);
    TestEqual(TEXT("...with every table"), Reloaded->Tables.Num(), NumSaved);

    // 3. the reloaded tables are FRESH: for the resolver, and for a second bake.
    MeshSun::SetLibraryOverrideForTest(Reloaded);
    UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    TestTrue(TEXT("the reloaded cube table resolves from the LIBRARY"),
             MeshSun::Resolve(Cube).Source == MeshSun::ESource::Library);
    MeshSun::FBakeReport R2;
    TestTrue(TEXT("bake 2 succeeded"), MeshSun::BakeMapsAndSave({ Map }, nullptr, Opt, R2, Summary));
    AddInfo(Summary);
    TestTrue(TEXT("bake 2: every table FRESH, nothing built, nothing pruned"),
             R2.Fresh == R2.MeshesSeen && R2.Built == 0 && R2.Pruned == 0);

    // 4. prune: an entry nobody collected goes under -Prune; a SUB-OBJECT path goes always.
    FRsMeshSunTable Stray;
    Stray.Mesh = TSoftObjectPtr<UStaticMesh>(FSoftObjectPath(TEXT("/Game/NotCollected/SM_Stray.SM_Stray")));
    FRsMeshSunTable SubObj;
    SubObj.Mesh = TSoftObjectPtr<UStaticMesh>(FSoftObjectPath(TEXT("/Game/Maps/M.M:PersistentLevel.Landscape_1.LandscapeNaniteMesh_0")));
    Reloaded->Tables.Add(Stray);
    Reloaded->Tables.Add(SubObj);
    MeshSun::FBakeOptions NoPrune = Opt;
    NoPrune.bPrune = false;
    MeshSun::FBakeReport R3;
    MeshSun::BakeMapsAndSave({ Map }, nullptr, NoPrune, R3, Summary);
    TestEqual(TEXT("without -Prune: only the sub-object entry is removed"), R3.Pruned, 1);
    TestTrue(TEXT("...the stray entry stays"), Reloaded->Tables.ContainsByPredicate(
        [](const FRsMeshSunTable& T) { return T.Mesh.ToSoftObjectPath().ToString().Contains(TEXT("SM_Stray")); }));
    MeshSun::FBakeReport R4;
    MeshSun::BakeMapsAndSave({ Map }, nullptr, Opt, R4, Summary);
    TestEqual(TEXT("with -Prune: the stray entry is removed"), R4.Pruned, 1);
    TestEqual(TEXT("...leaving exactly the collected tables"), Reloaded->Tables.Num(), NumSaved);
    return true;
}

// ============================================================================
// Extra assets: what one entry names
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableExtraAssetsTest,
    "RealisticSensors.Thermal.MeshSunTableExtraAssets",
    TestFlags)
bool FRSThermalMeshSunTableExtraAssetsTest::RunTest(const FString& Parameters)
{
    UStaticMesh* Cube     = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    UStaticMesh* Sphere   = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
    UStaticMesh* Plane    = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Plane.Plane"));
    UStaticMesh* Cone     = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cone.Cone"));
    UStaticMesh* Cylinder = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
    if (!Cube || !Sphere || !Plane || !Cone || !Cylinder)
    {
        AddError(TEXT("could not load the engine basic shapes"));
        return false;
    }

    // One entry -> exactly these meshes, and no error.
    auto ExpectExactly = [this](const FString& Entry, std::initializer_list<UStaticMesh*> Want)
    {
        TSet<UStaticMesh*> Got;
        TArray<FString> Errors;
        MeshSun::CollectStaticMeshesFromAsset(Entry, Got, Errors);
        TArray<FString> Names;
        for (const UStaticMesh* M : Got) { Names.Add(GetNameSafe(M)); }
        Names.Sort();
        bool bAll = Got.Num() == (int32)Want.size();
        for (UStaticMesh* M : Want) { bAll &= Got.Contains(M); }
        TestTrue(FString::Printf(TEXT("%s names exactly %d mesh(es) (got: %s)"), *Entry, (int32)Want.size(),
                                 *FString::Join(Names, TEXT(", "))), bAll);
        TestEqual(FString::Printf(TEXT("%s: no error (%s)"), *Entry, *FString::Join(Errors, TEXT("; "))),
                  Errors.Num(), 0);
    };
    // One entry -> nothing, and ONE error naming the entry.
    auto ExpectError = [this](const FString& Entry, const TCHAR* Why)
    {
        TSet<UStaticMesh*> Got;
        TArray<FString> Errors;
        MeshSun::CollectStaticMeshesFromAsset(Entry, Got, Errors);
        TestEqual(FString::Printf(TEXT("%s (%s): names no mesh"), *Entry, Why), Got.Num(), 0);
        TestEqual(FString::Printf(TEXT("%s (%s): exactly one error"), *Entry, Why), Errors.Num(), 1);
        if (Errors.Num() == 1)
        {
            AddInfo(FString::Printf(TEXT("[extra assets] %s"), *Errors[0]));
            TestTrue(FString::Printf(TEXT("%s (%s): the error names the entry"), *Entry, Why),
                     Errors[0].Contains(Entry));
        }
    };

    // ---- a static mesh, by package path and by full object path --------------------------------
    ExpectExactly(TEXT("/Engine/BasicShapes/Cube"), { Cube });
    ExpectExactly(TEXT("/Engine/BasicShapes/Cube.Cube"), { Cube });

    // ---- a content folder -----------------------------------------------------------------------
    {
        TSet<UStaticMesh*> Got;
        TArray<FString> Errors;
        MeshSun::CollectStaticMeshesFromAsset(TEXT("/Engine/BasicShapes/"), Got, Errors);
        TestEqual(TEXT("/Engine/BasicShapes/: no error"), Errors.Num(), 0);
        TestTrue(FString::Printf(TEXT("/Engine/BasicShapes/ names at least the five basic shapes (got %d)"), Got.Num()),
                 Got.Contains(Cube) && Got.Contains(Sphere) && Got.Contains(Plane) && Got.Contains(Cone)
                 && Got.Contains(Cylinder));
        // RECURSIVE: this folder holds its mesh one level down (Meshes/SM_MeshSunNestedCube, a saved copy of the
        // engine Cube kept for this check; the folder search needs a content folder on disk, so a /Temp mesh made
        // in memory is not found).
        TSet<UStaticMesh*> GotDeep;
        MeshSun::CollectStaticMeshesFromAsset(TEXT("/RealisticSensors/Tests/MeshSun/"), GotDeep, Errors);
        TestEqual(TEXT("/RealisticSensors/Tests/MeshSun/: no error"), Errors.Num(), 0);
        bool bReachedSubFolder = false;
        for (const UStaticMesh* M : GotDeep)
        {
            bReachedSubFolder |= M && M->GetPathName()
                == TEXT("/RealisticSensors/Tests/MeshSun/Meshes/SM_MeshSunNestedCube.SM_MeshSunNestedCube");
        }
        TestTrue(TEXT("/RealisticSensors/Tests/MeshSun/ reaches Meshes/SM_MeshSunNestedCube (a sub-folder)"),
                 bReachedSubFolder);
    }

    // ---- Blueprints -----------------------------------------------------------------------------
    FScratchBlueprints Bps;
    // (1) a construction-script static-mesh component -> its mesh; the entry with or without _C.
    UBlueprint* BpCube = Bps.Make(AActor::StaticClass(), TEXT("BP_Cube"));
    if (!TestNotNull(TEXT("BP_Cube was created"), BpCube)) { return false; }
    USCS_Node* CubeNode = nullptr;
    {
        CubeNode = BpCube->SimpleConstructionScript->CreateNode(UStaticMeshComponent::StaticClass(), TEXT("Body"));
        BpCube->SimpleConstructionScript->AddNode(CubeNode);
        CastChecked<UStaticMeshComponent>(CubeNode->ComponentTemplate)->SetStaticMesh(Cube);
        FScratchBlueprints::Compile(BpCube);
    }
    const FString CubeEntry = FScratchBlueprints::Entry(BpCube);
    ExpectExactly(CubeEntry, { Cube });
    ExpectExactly(CubeEntry + TEXT("_C"), { Cube });
    ExpectExactly(CubeEntry + TEXT(".") + BpCube->GetName(), { Cube });
    ExpectExactly(CubeEntry + TEXT(".") + BpCube->GetName() + TEXT("_C"), { Cube });

    // (2) a CHILD Blueprint adding an INSTANCED component -> the parent's mesh and its own.
    UBlueprint* BpChild = Bps.Make(BpCube->GeneratedClass, TEXT("BP_CubeChild"));
    if (!TestNotNull(TEXT("BP_CubeChild was created"), BpChild)) { return false; }
    FScratchBlueprints::AddNode<UInstancedStaticMeshComponent>(BpChild, TEXT("Rotors"))->SetStaticMesh(Sphere);
    FScratchBlueprints::Compile(BpChild);
    ExpectExactly(FScratchBlueprints::Entry(BpChild), { Cube, Sphere });

    // (3) a child that OVERRIDES the inherited component's mesh (InheritableComponentHandler) -> the
    //     override; the parent's own template rides along (a spare table is free).
    UBlueprint* BpOverride = Bps.Make(BpCube->GeneratedClass, TEXT("BP_CubeOverride"));
    if (!TestNotNull(TEXT("BP_CubeOverride was created"), BpOverride)) { return false; }
    {
        UInheritableComponentHandler* Ich = BpOverride->GetInheritableComponentHandler(/*bCreateIfNecessary*/ true);
        UStaticMeshComponent* Over = Ich
            ? Cast<UStaticMeshComponent>(Ich->CreateOverridenComponentTemplate(FComponentKey(CubeNode))) : nullptr;
        if (!TestNotNull(TEXT("the inherited-component override template was created"), Over)) { return false; }
        Over->SetStaticMesh(Cone);
        FScratchBlueprints::Compile(BpOverride);
    }
    ExpectExactly(FScratchBlueprints::Entry(BpOverride), { Cube, Cone });

    // (4) a NATIVE default sub-object, its mesh set on the Blueprint's class default object.
    UBlueprint* BpNative = Bps.Make(AStaticMeshActor::StaticClass(), TEXT("BP_NativeMesh"));
    if (!TestNotNull(TEXT("BP_NativeMesh was created"), BpNative)) { return false; }
    {
        FScratchBlueprints::Compile(BpNative);
        AStaticMeshActor* Cdo = Cast<AStaticMeshActor>(BpNative->GeneratedClass->GetDefaultObject());
        if (!TestNotNull(TEXT("BP_NativeMesh has a StaticMeshActor default object"), Cdo)) { return false; }
        Cdo->GetStaticMeshComponent()->SetStaticMesh(Cylinder);
    }
    ExpectExactly(FScratchBlueprints::Entry(BpNative), { Cylinder });

    // (5) a child ACTOR component of (1) -> (1)'s mesh.
    UBlueprint* BpHost = Bps.Make(AActor::StaticClass(), TEXT("BP_Host"));
    if (!TestNotNull(TEXT("BP_Host was created"), BpHost)) { return false; }
    FScratchBlueprints::AddNode<UChildActorComponent>(BpHost, TEXT("Payload"))->SetChildActorClass(BpCube->GeneratedClass.Get());
    FScratchBlueprints::Compile(BpHost);
    ExpectExactly(FScratchBlueprints::Entry(BpHost), { Cube });

    // ---- an entry that names NOTHING is an error -------------------------------------------------
    UBlueprint* BpEmpty = Bps.Make(AActor::StaticClass(), TEXT("BP_NoMesh"));
    if (!TestNotNull(TEXT("BP_NoMesh was created"), BpEmpty)) { return false; }
    FScratchBlueprints::AddNode<USceneComponent>(BpEmpty, TEXT("Root"));
    FScratchBlueprints::Compile(BpEmpty);
    ExpectError(FScratchBlueprints::Entry(BpEmpty), TEXT("a Blueprint with no static mesh"));
    ExpectError(TEXT("/Game/RsNoSuchFolder/SM_Nope"), TEXT("a bogus asset path"));
    ExpectError(TEXT("/Game/RsNoSuchFolder/"), TEXT("a bogus folder"));
    ExpectError(TEXT("/Engine/EngineFonts/"), TEXT("a folder with no static mesh"));
    ExpectError(TEXT("/Engine/BasicShapes/BasicShapeMaterial"), TEXT("an asset that is neither"));
    ExpectError(TEXT("NotAPackagePath"), TEXT("not a long package path"));
    // `X_C` is read as `X` only for a Blueprint: a mesh entry with a stray _C is a typo, never the
    // other mesh (this is how a renamed SM_Rock_C would silently bake SM_Rock).
    ExpectError(TEXT("/Engine/BasicShapes/Cube_C"), TEXT("a _C whose stripped name is a mesh, not a Blueprint"));

    // (6) the template of a component a construction script ADDS (an AddComponent node's), in the
    //     shape a compile leaves it: outered to the generated class, listed in its ComponentTemplates.
    //     DEBT: put there by hand — this test builds no AddComponent graph node; the proper version
    //     compiles one and reads the template the compiler produced.
    UBlueprint* BpAdds = Bps.Make(AActor::StaticClass(), TEXT("BP_AddsComponent"));
    if (!TestNotNull(TEXT("BP_AddsComponent was created"), BpAdds)) { return false; }
    {
        FScratchBlueprints::Compile(BpAdds);
        UBlueprintGeneratedClass* Bpgc = Cast<UBlueprintGeneratedClass>(BpAdds->GeneratedClass);
        if (!TestNotNull(TEXT("BP_AddsComponent has a generated class"), Bpgc)) { return false; }
        UStaticMeshComponent* Added = NewObject<UStaticMeshComponent>(Bpgc, TEXT("NODE_AddStaticMeshComponent-0"),
                                                                      RF_ArchetypeObject | RF_Public);
        Added->SetStaticMesh(Plane);
        Bpgc->ComponentTemplates.Add(Added);
    }
    ExpectExactly(FScratchBlueprints::Entry(BpAdds), { Plane });

    // (7) a Blueprint that was never compiled has no class to walk: said as that, not as "not a Blueprint".
    {
        const FString PkgName = TEXT("/Temp/RealisticSensorsTests/RsMeshSunTableTests/BP_Uncompiled_") + Bps.Tag;
        UBlueprint* Uncompiled = NewObject<UBlueprint>(CreatePackage(*PkgName), *FPackageName::GetShortName(PkgName),
                                                       RF_Public | RF_Transient);
        TStrongObjectPtr<UBlueprint> Keep(Uncompiled);
        TSet<UStaticMesh*> Got;
        TArray<FString> Errors;
        MeshSun::CollectStaticMeshesFromAsset(PkgName, Got, Errors);
        TestTrue(FString::Printf(TEXT("an uncompiled Blueprint: one error saying it has no compiled class (%s)"),
                                 *FString::Join(Errors, TEXT("; "))),
                 Got.Num() == 0 && Errors.Num() == 1 && Errors[0].Contains(TEXT("no compiled class")));
        Uncompiled->GetPackage()->SetDirtyFlag(false);
        Uncompiled->MarkAsGarbage();
    }
    return true;
}

// ============================================================================
// Extra assets: the Blueprint walk through child actor classes
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableExtraAssetsChildActorsTest,
    "RealisticSensors.Thermal.MeshSunTableExtraAssetsChildActors",
    TestFlags)
bool FRSThermalMeshSunTableExtraAssetsChildActorsTest::RunTest(const FString& Parameters)
{
    UStaticMesh* Cube   = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    UStaticMesh* Sphere = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
    if (!Cube || !Sphere) { AddError(TEXT("could not load the engine basic shapes")); return false; }

    auto Names = [this](const FString& Entry, std::initializer_list<UStaticMesh*> Want)
    {
        TSet<UStaticMesh*> Got;
        TArray<FString> Errors;
        MeshSun::CollectStaticMeshesFromAsset(Entry, Got, Errors);
        bool bAll = Got.Num() == (int32)Want.size();
        for (UStaticMesh* M : Want) { bAll &= Got.Contains(M); }
        TestTrue(FString::Printf(TEXT("%s names exactly %d mesh(es) (got %d; errors: %s)"), *Entry, (int32)Want.size(),
                                 Got.Num(), *FString::Join(Errors, TEXT("; "))), bAll && Errors.Num() == 0);
    };

    FScratchBlueprints Bps;
    // ---- a chain three deep: Outer's child is Mid, Mid's child is Inner, Inner carries the mesh ----
    UBlueprint* Inner = Bps.Make(AActor::StaticClass(), TEXT("BP_ChainInner"));
    UBlueprint* Mid   = Bps.Make(AActor::StaticClass(), TEXT("BP_ChainMid"));
    UBlueprint* Outer = Bps.Make(AActor::StaticClass(), TEXT("BP_ChainOuter"));
    if (!Inner || !Mid || !Outer) { AddError(TEXT("could not create the chain Blueprints")); return false; }
    FScratchBlueprints::AddNode<UStaticMeshComponent>(Inner, TEXT("Body"))->SetStaticMesh(Cube);
    FScratchBlueprints::Compile(Inner);
    FScratchBlueprints::AddNode<UChildActorComponent>(Mid, TEXT("Payload"))->SetChildActorClass(Inner->GeneratedClass.Get());
    FScratchBlueprints::Compile(Mid);
    FScratchBlueprints::AddNode<UChildActorComponent>(Outer, TEXT("Carrier"))->SetChildActorClass(Mid->GeneratedClass.Get());
    FScratchBlueprints::Compile(Outer);
    Names(FScratchBlueprints::Entry(Outer), { Cube });

    // ---- a CYCLE: A's child is B and B's child is A. The walk must end, with both meshes. --------
    // (Remove the walk's visited-class guard and this recurses until the stack is gone.)
    UBlueprint* A = Bps.Make(AActor::StaticClass(), TEXT("BP_CycleA"));
    UBlueprint* B = Bps.Make(AActor::StaticClass(), TEXT("BP_CycleB"));
    if (!A || !B) { AddError(TEXT("could not create the cycle Blueprints")); return false; }
    FScratchBlueprints::AddNode<UStaticMeshComponent>(A, TEXT("Body"))->SetStaticMesh(Cube);
    UChildActorComponent* AChild = FScratchBlueprints::AddNode<UChildActorComponent>(A, TEXT("Child"));
    FScratchBlueprints::Compile(A);
    FScratchBlueprints::AddNode<UStaticMeshComponent>(B, TEXT("Body"))->SetStaticMesh(Sphere);
    FScratchBlueprints::AddNode<UChildActorComponent>(B, TEXT("Child"))->SetChildActorClass(A->GeneratedClass.Get());
    FScratchBlueprints::Compile(B);
    // Closed AFTER both classes exist. The node template is the compiled class's own (the class
    // shares its Blueprint's construction script), so no recompile is needed for the walk to see it.
    AChild->SetChildActorClass(B->GeneratedClass.Get());
    TestTrue(TEXT("the cycle is closed: A's child class is B, B's is A"),
             AChild->GetChildActorClass() == B->GeneratedClass.Get());
    Names(FScratchBlueprints::Entry(A), { Cube, Sphere });
    Names(FScratchBlueprints::Entry(B), { Cube, Sphere });
    return true;
}

// ============================================================================
// Extra assets: a child-actor component met INSIDE the object-hash iteration
// ============================================================================
//
// In the chain and cycle above every child-actor component is a construction-script TEMPLATE:
// the walk visits it directly (CollectFromTemplate's own argument), never inside its
// ForEachObjectWithOuter. Here the component is a native default sub-object, nested under the
// Blueprint's class default object, so it is met inside that iteration — where the walk must
// only NOTE the child class and walk it afterwards.
//   (1) reach: the nested component's child class is walked — its mesh is named;
//   (2) deferral: the child class has NO default object yet, so walking it creates one. Done
//       inside the iteration that is an engine check ("...while iterating UObject hash
//       tables"), i.e. the run dies; done after it, the walk returns and the class has its
//       default object.
// The child class is written into the component by reflection: SetChildActorClass would build a
// child actor TEMPLATE under the component (its meshes would be found without walking the class)
// and would create the class's default object itself.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableExtraAssetsNestedChildActorTest,
    "RealisticSensors.Thermal.MeshSunTableExtraAssetsNestedChildActor",
    TestFlags)
bool FRSThermalMeshSunTableExtraAssetsNestedChildActorTest::RunTest(const FString& Parameters)
{
    UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    if (!Cube) { AddError(TEXT("could not load the engine cube")); return false; }
    const FObjectPropertyBase* ChildClassProperty =
        FindFProperty<FObjectPropertyBase>(UChildActorComponent::StaticClass(), TEXT("ChildActorClass"));
    if (!ChildClassProperty) { AddError(TEXT("UChildActorComponent has no ChildActorClass property")); return false; }

    FScratchBlueprints Bps;
    UBlueprint* Inner = Bps.Make(AActor::StaticClass(), TEXT("BP_NestedInner"));
    UBlueprint* Host = Bps.Make(ATestChildActorHost::StaticClass(), TEXT("BP_NestedHost"));
    if (!Inner || !Host) { AddError(TEXT("could not create the Blueprints")); return false; }
    FScratchBlueprints::AddNode<UStaticMeshComponent>(Inner, TEXT("Body"))->SetStaticMesh(Cube);
    FScratchBlueprints::Compile(Inner);
    FScratchBlueprints::Compile(Host);

    // The host Blueprint's own default object carries the native child-actor component, nested.
    ATestChildActorHost* HostDefault = Cast<ATestChildActorHost>(Host->GeneratedClass->GetDefaultObject());
    if (!HostDefault || !HostDefault->Payload) { AddError(TEXT("the host Blueprint's default object has no Payload component")); return false; }
    UChildActorComponent* Nested = HostDefault->Payload;
    TestTrue(TEXT("precondition: the child-actor component is nested under the class default object"),
        Nested->GetOuter() == HostDefault && Nested->IsTemplate());
    TestTrue(TEXT("precondition: the host Blueprint has no construction-script child-actor template of its own"),
        Host->SimpleConstructionScript->GetAllNodes().FilterByPredicate([](const USCS_Node* N)
            { return N && Cast<UChildActorComponent>(N->ComponentTemplate); }).Num() == 0);

    auto Walk = [&Host](TSet<UStaticMesh*>& OutMeshes, TArray<FString>& OutErrors)
    {
        MeshSun::CollectStaticMeshesFromAsset(FScratchBlueprints::Entry(Host), OutMeshes, OutErrors);
    };

    // ---- (1) reach -----------------------------------------------------------------------------
    ChildClassProperty->SetObjectPropertyValue_InContainer(Nested, Inner->GeneratedClass.Get());
    TestTrue(TEXT("precondition: the nested component names the inner class, with no child actor template"),
        Nested->GetChildActorClass() == Inner->GeneratedClass.Get() && Nested->GetChildActorTemplate() == nullptr);
    {
        TSet<UStaticMesh*> Meshes;
        TArray<FString> Errors;
        Walk(Meshes, Errors);
        TestTrue(FString::Printf(TEXT("the nested component's child class was walked: its mesh is named (got %d; errors: %s)"),
            Meshes.Num(), *FString::Join(Errors, TEXT("; "))), Meshes.Num() == 1 && Meshes.Contains(Cube) && Errors.Num() == 0);
    }

    // ---- (2) deferral --------------------------------------------------------------------------
    // A class with no default object: a bare class under AStaticMeshActor, linked and never asked
    // for its default object. Rooted for the life of the process (a class is not worth a GC risk).
    UClass* Fresh = NewObject<UClass>(GetTransientPackage(),
        *FString::Printf(TEXT("RsTestNoDefaultObjectActor_%s"), *Bps.Tag), RF_Public | RF_Transient);
    Fresh->SetSuperStruct(AStaticMeshActor::StaticClass());
    Fresh->ClassWithin = AStaticMeshActor::StaticClass()->ClassWithin;
    Fresh->ClassConfigName = AStaticMeshActor::StaticClass()->ClassConfigName;
    Fresh->ClassFlags |= (AStaticMeshActor::StaticClass()->ClassFlags & CLASS_Inherit);
    Fresh->ClassCastFlags |= AStaticMeshActor::StaticClass()->ClassCastFlags;
    Fresh->Bind();
    Fresh->StaticLink(true);
    Fresh->AddToRoot();
    if (!TestNull(TEXT("precondition: the child class has no default object yet"), Fresh->GetDefaultObject(/*bCreateIfNeeded*/ false)))
    {
        return false;
    }
    ChildClassProperty->SetObjectPropertyValue_InContainer(Nested, Fresh);
    {
        TSet<UStaticMesh*> Meshes;
        TArray<FString> Errors;
        Walk(Meshes, Errors);   // walking Fresh inside the hash iteration is an engine check: the run dies here
        TestNotNull(TEXT("the walk reached the child class: it now has its default object"),
            Fresh->GetDefaultObject(/*bCreateIfNeeded*/ false));
        TestEqual(TEXT("which carries no mesh"), Meshes.Num(), 0);
    }

    ChildClassProperty->SetObjectPropertyValue_InContainer(Nested, nullptr);
    return true;
}

// ============================================================================
// Extra assets: the bake keeps them through -Prune
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableBakeExtraAssetsTest,
    "RealisticSensors.Thermal.MeshSunTableBakeExtraAssets",
    TestFlags)
bool FRSThermalMeshSunTableBakeExtraAssetsTest::RunTest(const FString& Parameters)
{
    TArray<UObject*> Scratch;   // the mesh copy and the library this test leaves in memory
    ON_SCOPE_EXIT
    {
        MeshSun::SetLibraryOverrideForTest(nullptr);
        for (UObject* Asset : Scratch) { ReleaseScratchAsset(Asset); }
    };
    UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    if (!Cube) { AddError(TEXT("could not load the engine cube")); return false; }

    FScratchBlueprints Bps;
    // The extra mesh: a private cube copy that IS its package's asset — placed by no map and not
    // one of the always-baked basic shapes, so only the extra-asset list can bring it in.
    const FString MeshPkgName = TEXT("/Temp/RealisticSensorsTests/RsMeshSunTableTests/SM_SpawnedOnly_") + Bps.Tag;
    UStaticMesh* Extra = DuplicateObject<UStaticMesh>(Cube, CreatePackage(*MeshPkgName),
                                                      *FPackageName::GetShortName(MeshPkgName));
    Scratch.Add(Extra);   // the copy keeps the cube's RF_Standalone, so it lives until released
    Extra->Build(/*bInSilent*/ true);
    FStaticMeshCompilingManager::Get().FinishCompilation({ Extra });
    const FSoftObjectPath ExtraPath(Extra);

    UBlueprint* BpSpawned = Bps.Make(AActor::StaticClass(), TEXT("BP_Spawned"));
    if (!TestNotNull(TEXT("BP_Spawned was created"), BpSpawned)) { return false; }
    FScratchBlueprints::AddNode<UStaticMeshComponent>(BpSpawned, TEXT("Body"))->SetStaticMesh(Extra);
    FScratchBlueprints::Compile(BpSpawned);

    const FString PkgName = FString::Printf(TEXT("/Temp/RealisticSensorsTests/RsMeshSunTableTests/RS_MeshSunTables_%s"), *Bps.Tag);
    MeshSun::FBakeOptions Opt;
    Opt.LibraryPath = FSoftObjectPath(PkgName + TEXT(".") + FPackageName::GetShortName(PkgName));
    Opt.bPrune = true;
    Opt.ExtraAssets = { FScratchBlueprints::Entry(BpSpawned) };
    const FString File = FPackageName::LongPackageNameToFilename(PkgName, FPackageName::GetAssetPackageExtension());
    ON_SCOPE_EXIT { IFileManager::Get().Delete(*File, false, true, true); };
    auto HasExtra = [&ExtraPath](const URsMeshSunTableLibrary* Lib)
    {
        return Lib->Tables.ContainsByPredicate(
            [&ExtraPath](const FRsMeshSunTable& T) { return T.Mesh.ToSoftObjectPath() == ExtraPath; });
    };

    // 1. an ASSETS-ONLY bake (no map): the five basic shapes plus the Blueprint's mesh.
    MeshSun::FBakeReport R1;
    FString Summary;
    const bool bOk1 = MeshSun::BakeMapsAndSave({}, nullptr, Opt, R1, Summary);
    AddInfo(Summary);
    TestTrue(TEXT("bake 1 (no map, one extra asset) succeeded"), bOk1);
    TestEqual(TEXT("bake 1: the extra asset named ONE mesh"), R1.ExtraAssetMeshes, 1);
    TestEqual(TEXT("bake 1: ...which no map places"), R1.ExtraAssetMeshesUnplaced, 1);
    TestEqual(TEXT("bake 1: six meshes built (five basic shapes + the extra one)"), R1.Built, 6);
    TestTrue(TEXT("bake 1: the summary reports the extra asset's mesh"),
             Summary.Contains(TEXT("1 extra asset(s) named 1 mesh(es)")));
    URsMeshSunTableLibrary* Lib = Cast<URsMeshSunTableLibrary>(Opt.LibraryPath.ResolveObject());
    if (!TestNotNull(TEXT("the scratch library exists"), Lib)) { return false; }
    Scratch.Add(Lib);
    TestTrue(TEXT("bake 1: the extra mesh HAS a table"), HasExtra(Lib));
    TestTrue(TEXT("bake 1 SAVED the library file"), IFileManager::Get().FileSize(*File) > 0);

    // 2. -Prune with the list: a stray entry goes, the extra mesh's table STAYS (and is fresh).
    FRsMeshSunTable Stray;
    Stray.Mesh = TSoftObjectPtr<UStaticMesh>(FSoftObjectPath(TEXT("/Game/NotCollected/SM_Stray.SM_Stray")));
    Lib->Tables.Add(Stray);
    MeshSun::FBakeReport R2;
    TestTrue(TEXT("bake 2 succeeded"), MeshSun::BakeMapsAndSave({}, nullptr, Opt, R2, Summary));
    TestEqual(TEXT("bake 2 (-Prune, with the list): only the stray entry is pruned"), R2.Pruned, 1);
    TestTrue(TEXT("bake 2: every collected table was fresh, the extra one included"),
             R2.Fresh == 6 && R2.Built == 0);
    TestTrue(TEXT("bake 2: the extra mesh's table SURVIVED the prune"), HasExtra(Lib));

    // 3. the control: the same prune WITHOUT the list removes it — the list is what kept it.
    MeshSun::FBakeOptions NoList = Opt;
    NoList.ExtraAssets.Reset();
    MeshSun::FBakeReport R3;
    TestTrue(TEXT("bake 3 succeeded"), MeshSun::BakeMapsAndSave({}, nullptr, NoList, R3, Summary));
    TestEqual(TEXT("bake 3 (-Prune, no list): the extra mesh's entry is pruned"), R3.Pruned, 1);
    TestFalse(TEXT("bake 3: the extra mesh has no table any more"), HasExtra(Lib));

    // 4. a COLLECTION error costs nothing. The case that matters: the entry that accounted for a
    //    table is mistyped (or its asset was renamed) on a pruning bake. Going on would prune that
    //    table and SAVE the library without it before returning false.
    MeshSun::FBakeReport R4;
    TestTrue(TEXT("bake 4 (the list again) succeeded"), MeshSun::BakeMapsAndSave({}, nullptr, Opt, R4, Summary));
    TestTrue(TEXT("bake 4: the extra mesh has its table back, saved"), HasExtra(Lib) && R4.Built == 1);
    const int32 NumBefore = Lib->Tables.Num();
    TArray<uint8> BytesBefore, BytesAfter;
    TestTrue(TEXT("the saved library file is readable"), FFileHelper::LoadFileToArray(BytesBefore, *File) && BytesBefore.Num() > 0);

    MeshSun::FBakeOptions Typo = Opt;
    Typo.ExtraAssets = { FScratchBlueprints::Entry(BpSpawned) + TEXT("_Typo") };
    MeshSun::FBakeReport R5;
    TestFalse(TEXT("bake 5 (-Prune, the entry mistyped) FAILED"), MeshSun::BakeMapsAndSave({}, nullptr, Typo, R5, Summary));
    AddInfo(Summary);
    TestEqual(TEXT("bake 5: one collection error"), R5.Errors.Num(), 1);
    TestTrue(TEXT("bake 5: nothing built, nothing pruned"), R5.Built == 0 && R5.Pruned == 0);
    TestTrue(TEXT("bake 5: the table the mistyped entry accounted for is STILL THERE"), HasExtra(Lib));
    TestEqual(TEXT("bake 5: the library holds what it held"), Lib->Tables.Num(), NumBefore);
    TestTrue(TEXT("bake 5: the library file's bytes are unchanged"),
             FFileHelper::LoadFileToArray(BytesAfter, *File) && BytesAfter == BytesBefore);

    // The same for a MAP that is not one (a package that loads but holds no world), good list beside it.
    MeshSun::FBakeReport R6;
    TestFalse(TEXT("bake 6 (-Prune, a map that is not a map) FAILED"),
              MeshSun::BakeMapsAndSave({ TEXT("/Engine/BasicShapes/Cube") }, nullptr, Opt, R6, Summary));
    TestEqual(TEXT("bake 6: one collection error"), R6.Errors.Num(), 1);
    TestTrue(TEXT("bake 6: the library holds what it held, the extra mesh's table included"),
             HasExtra(Lib) && Lib->Tables.Num() == NumBefore);
    TestTrue(TEXT("bake 6: the library file's bytes are unchanged"),
             FFileHelper::LoadFileToArray(BytesAfter, *File) && BytesAfter == BytesBefore);
    return true;
}

// ============================================================================
// An UNREADABLE library is refused, not replaced (testbed 2.1i, FIXME fix). A library package
// that exists but does not load — here a file of garbage bytes at the library's path — used to
// read as absent: a fresh library was created in its place and, being created, saved over the
// file, losing every table of a mesh that bake did not collect. The bake now returns false with an
// error naming the package, creates nothing, and writes nothing.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableBakeUnreadableLibraryTest,
    "RealisticSensors.Thermal.MeshSunTableBakeRefusesUnreadableLibrary",
    TestFlags)
bool FRSThermalMeshSunTableBakeUnreadableLibraryTest::RunTest(const FString& Parameters)
{
    const FString Tag = FGuid::NewGuid().ToString(EGuidFormats::Digits);
    const FString PkgName = FString::Printf(TEXT("/Temp/RealisticSensorsTests/RsMeshSunTableTests/RS_MeshSunTables_Unreadable_%s"), *Tag);
    MeshSun::FBakeOptions Opt;
    Opt.LibraryPath = FSoftObjectPath(PkgName + TEXT(".") + FPackageName::GetShortName(PkgName));
    const FString File = FPackageName::LongPackageNameToFilename(PkgName, FPackageName::GetAssetPackageExtension());
    ON_SCOPE_EXIT
    {
        // The pre-fix code created (and saved) a library here; let it go so the run stays clean.
        ReleaseScratchAsset(Opt.LibraryPath.ResolveObject());
        IFileManager::Get().Delete(*File, false, true, true);
    };

    // The "library": a file that exists at the package's path and is not a package.
    TArray<uint8> Garbage;
    Garbage.SetNumUninitialized(4096);
    for (int32 i = 0; i < Garbage.Num(); ++i) { Garbage[i] = (uint8)((i * 131 + 7) & 0xFF); }
    if (!TestTrue(TEXT("the unreadable library file was written"), FFileHelper::SaveArrayToFile(Garbage, *File)))
    {
        return false;
    }
    TestTrue(TEXT("the package EXISTS (the case under test)"), FPackageName::DoesPackageExist(PkgName));

    // The engine's own word on the file, from the one TryLoad the bake makes.
    AddExpectedErrorPlain(TEXT("is invalid. Check that the file is of the expected type and not corrupted"),
                          EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("Failed to find object"), EAutomationExpectedErrorFlags::Contains, 0);

    MeshSun::FBakeReport Report;
    FString Summary;
    const bool bOk = MeshSun::BakeMapsAndSave({}, nullptr, Opt, Report, Summary);
    AddInfo(Summary);
    TestFalse(TEXT("the bake FAILS on an unreadable library"), bOk);
    TestTrue(TEXT("an error names the library package"),
             Report.Errors.ContainsByPredicate([&PkgName](const FString& E) { return E.Contains(PkgName); }));
    TestTrue(TEXT("the summary says it failed"), Summary.Contains(TEXT("FAILED")));
    TestEqual(TEXT("nothing was built"), Report.Built, 0);
    TestNull(TEXT("no library was created in its place"), Opt.LibraryPath.ResolveObject());
    TArray<uint8> After;
    TestTrue(TEXT("the file's bytes are unchanged (nothing was saved over it)"),
             FFileHelper::LoadFileToArray(After, *File) && After == Garbage);
    return true;
}

// The other cause (testbed 2.1i review): a library package that LOADS but holds no asset of the
// library's name — here a saved package whose only asset, with one table, is named otherwise. The
// bake refuses it the same way: false, the package named, nothing built, no asset of that name
// created beside the other, the file's bytes unchanged.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableBakeMisnamedLibraryTest,
    "RealisticSensors.Thermal.MeshSunTableBakeRefusesMisnamedLibrary",
    TestFlags)
bool FRSThermalMeshSunTableBakeMisnamedLibraryTest::RunTest(const FString& Parameters)
{
    const FString Tag = FGuid::NewGuid().ToString(EGuidFormats::Digits);
    const FString PkgName = FString::Printf(TEXT("/Temp/RealisticSensorsTests/RsMeshSunTableTests/RS_MeshSunTables_Misnamed_%s"), *Tag);
    MeshSun::FBakeOptions Opt;
    Opt.LibraryPath = FSoftObjectPath(PkgName + TEXT(".") + FPackageName::GetShortName(PkgName));
    const FString File = FPackageName::LongPackageNameToFilename(PkgName, FPackageName::GetAssetPackageExtension());

    UPackage* Pkg = CreatePackage(*PkgName);
    URsMeshSunTableLibrary* Other = NewObject<URsMeshSunTableLibrary>(Pkg, TEXT("SomeOtherName"), RF_Public | RF_Standalone);
    FRsMeshSunTable Kept;
    Kept.Mesh = TSoftObjectPtr<UStaticMesh>(FSoftObjectPath(TEXT("/Game/NotCollected/SM_Kept.SM_Kept")));
    Other->Tables.Add(Kept);
    ON_SCOPE_EXIT
    {
        ReleaseScratchAsset(Opt.LibraryPath.ResolveObject());   // the pre-fix code created one here
        ReleaseScratchAsset(Other);
        IFileManager::Get().Delete(*File, false, true, true);
    };
    {
        FSavePackageArgs Args;
        Args.TopLevelFlags = RF_Public | RF_Standalone;
        Args.SaveFlags = SAVE_NoError;
        IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), /*Tree*/ true);
        if (!TestTrue(TEXT("the misnamed library package was saved"), UPackage::SavePackage(Pkg, Other, *File, Args)))
        {
            return false;
        }
    }
    TestTrue(TEXT("the package EXISTS (the case under test)"), FPackageName::DoesPackageExist(PkgName));
    TArray<uint8> Before, After;
    TestTrue(TEXT("the saved file is readable"), FFileHelper::LoadFileToArray(Before, *File) && Before.Num() > 0);

    // TryLoad's own word on the missing asset.
    AddExpectedErrorPlain(TEXT("Failed to find object"), EAutomationExpectedErrorFlags::Contains, 0);

    MeshSun::FBakeReport Report;
    FString Summary;
    const bool bOk = MeshSun::BakeMapsAndSave({}, nullptr, Opt, Report, Summary);
    AddInfo(Summary);
    TestFalse(TEXT("the bake FAILS on a package with no asset of the library's name"), bOk);
    TestTrue(TEXT("an error names the library package"),
             Report.Errors.ContainsByPredicate([&PkgName](const FString& E) { return E.Contains(PkgName); }));
    TestEqual(TEXT("nothing was built"), Report.Built, 0);
    TestNull(TEXT("no asset of the library's name was created"), Opt.LibraryPath.ResolveObject());
    TestEqual(TEXT("the other asset keeps its one table"), Other->Tables.Num(), 1);
    TestTrue(TEXT("the file's bytes are unchanged (nothing was saved over it)"),
             FFileHelper::LoadFileToArray(After, *File) && After == Before);
    return true;
}

// ============================================================================
// The bake's argument parsing (commandlet and console command)
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableBakeArgumentsTest,
    "RealisticSensors.Thermal.MeshSunTableBakeArguments",
    TestFlags)
bool FRSThermalMeshSunTableBakeArgumentsTest::RunTest(const FString& Parameters)
{
    MeshSun::FBakeArguments A;
    FString Error;
    const TArray<FString> AB = { TEXT("/Game/A"), TEXT("/Game/B") };

    // ---- the commandlet ------------------------------------------------------------------------
    TestTrue(TEXT("maps + assets + -Prune parses"),
             MeshSun::ParseBakeCommandletParams(TEXT("-Maps=/Game/A+/Game/B -Assets=/Game/X/SM_M+/Game/BP/BP_D_C+/Game/V/ -Prune"), A, Error));
    TestTrue(TEXT("...the maps, '+'-joined"), A.Maps == AB);
    TestTrue(TEXT("...the assets, '+'-joined, in the three forms"),
             A.ExtraAssets == TArray<FString>({ TEXT("/Game/X/SM_M"), TEXT("/Game/BP/BP_D_C"), TEXT("/Game/V/") }));
    TestTrue(TEXT("...-Prune, and no -Parity"), A.bPrune && !A.bParity);

    TestTrue(TEXT("empty list items parse"), MeshSun::ParseBakeCommandletParams(TEXT("-Maps=+/Game/A++/Game/B+ -Parity"), A, Error));
    TestTrue(TEXT("...and are dropped"), A.Maps == AB && A.ExtraAssets.Num() == 0 && A.bParity && !A.bPrune);

    TestTrue(TEXT("quoted values parse"),
             MeshSun::ParseBakeCommandletParams(TEXT("-Maps=\"/Game/A+/Game/B\" \"-Assets=/Game/X/SM_M\""), A, Error));
    TestTrue(TEXT("...with the quotes trimmed"), A.Maps == AB && A.ExtraAssets == TArray<FString>({ TEXT("/Game/X/SM_M") }));

    TestTrue(TEXT("assets alone are a valid bake; a bare /token is a map; other switches are ignored"),
             MeshSun::ParseBakeCommandletParams(
                 TEXT("/Game/A -unattended -nullrhi -abslog=C:\\Logs\\bake.log "
                      "-ini:Game:[/Script/RealisticSensors.ThermalWorldSubsystem]:MeshSunTableLibrary=/Temp/L.L -assets=/Game/V/"),
                 A, Error));
    TestTrue(TEXT("...one map, one asset, no -Prune"),
             A.Maps == TArray<FString>({ TEXT("/Game/A") }) && A.ExtraAssets == TArray<FString>({ TEXT("/Game/V/") }) && !A.bPrune);
    TestTrue(TEXT("assets only parses"), MeshSun::ParseBakeCommandletParams(TEXT("-Assets=/Game/V/"), A, Error) && A.Maps.Num() == 0);

    // A second -Assets= / -Maps= is refused: the engine's parser would keep one, and -Prune would
    // then remove the other's tables.
    TestFalse(TEXT("-Assets= twice is refused"), MeshSun::ParseBakeCommandletParams(TEXT("-Maps=/Game/A -Assets=/Game/X -Assets=/Game/Y"), A, Error));
    TestTrue(FString::Printf(TEXT("...and says so (%s)"), *Error), Error.Contains(TEXT("-Assets=")) && Error.Contains(TEXT("2 times")));
    TestFalse(TEXT("-Maps= twice is refused, whatever the case"), MeshSun::ParseBakeCommandletParams(TEXT("-Maps=/Game/A -maps=/Game/B"), A, Error));
    TestTrue(FString::Printf(TEXT("...and says so (%s)"), *Error), Error.Contains(TEXT("-Maps=")) && Error.Contains(TEXT("2 times")));
    TestFalse(TEXT("neither maps nor assets is refused"), MeshSun::ParseBakeCommandletParams(TEXT("-Prune -unattended"), A, Error));
    TestTrue(FString::Printf(TEXT("...with the usage (%s)"), *Error), Error.Contains(TEXT("no maps and no assets")) && Error.Contains(TEXT("-Assets=")));
    TestFalse(TEXT("an empty -Maps= with no assets is refused too"), MeshSun::ParseBakeCommandletParams(TEXT("-Maps= -Prune"), A, Error));

    // ---- the console command -------------------------------------------------------------------
    TestTrue(TEXT("console: maps and one Assets= parse"),
             MeshSun::ParseBakeConsoleArgs({ TEXT("/Game/A"), TEXT("Assets=/Game/X/SM_M+/Game/V/"), TEXT("/Game/B") }, A, Error));
    TestTrue(TEXT("...every other argument is a map"), A.Maps == AB);
    TestTrue(TEXT("...Assets= is the '+'-joined extra assets"),
             A.ExtraAssets == TArray<FString>({ TEXT("/Game/X/SM_M"), TEXT("/Game/V/") }));
    TestTrue(TEXT("console: no arguments is valid (the loaded world's levels)"),
             MeshSun::ParseBakeConsoleArgs({}, A, Error) && A.Maps.Num() == 0 && A.ExtraAssets.Num() == 0);
    TestTrue(TEXT("console: a quoted Assets= value is trimmed, empty items dropped"),
             MeshSun::ParseBakeConsoleArgs({ TEXT("assets=\"/Game/A++/Game/B\"") }, A, Error) && A.ExtraAssets == AB && A.Maps.Num() == 0);
    TestFalse(TEXT("console: Assets= twice is refused"),
              MeshSun::ParseBakeConsoleArgs({ TEXT("Assets=/Game/X"), TEXT("Assets=/Game/Y") }, A, Error));
    TestTrue(FString::Printf(TEXT("...and says so (%s)"), *Error), Error.Contains(TEXT("Assets=")) && Error.Contains(TEXT("2 times")));
    return true;
}

// ============================================================================
// A7: the unmeasured count reaches frame metadata
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshSunTableMetadataTest,
    "RealisticSensors.Thermal.MeshSunTableMetadata",
    TestFlags)
bool FRSThermalMeshSunTableMetadataTest::RunTest(const FString& Parameters)
{
    // The capture itself (CapturePasses writes the subsystem's count into the frame's copy) needs a
    // renderer; from the copy on, the path is the real one: the computing, the delivery, PopulateFrameMetadata.
    AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.HostActor) { AddError(TEXT("no fixture")); return false; }
    UTestQueuedThermalSensor* Sensor = NewObject<UTestQueuedThermalSensor>(Fx.HostActor);
    FSensorTimingInfo T;
    T.FrameNumber = 42;
    const FString J = RealisticSensorsTests::DeliveredThermalMetadata(*Sensor, T,
        [](FThermalFrameSettings& Copy) { Copy.PatternMeanUnmeasuredMeshes = 3; });
    TestTrue(TEXT("frame metadata carries thermal_stats.pattern_mean_unmeasured_meshes = 3"),
             J.Contains(TEXT("\"pattern_mean_unmeasured_meshes\":3")));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
