// ThermalMeshPatternMeanTests.cpp -- the fence for the per-mesh pattern mean: a per-actor mesh
// MID pushes ITS OWN measured sun-pattern mean, not the isotropic 0.25.
//
// The quantity under test is UThermalWorldSubsystem::ComputeActorSunPatternMean: the
// AREA-weighted mean of saturate(dot(N, SunDirToward)) over the actor's static-mesh LOD0 FACE
// normals (since ADR-0038 read from each mesh's baked LOCAL table and folded under its world
// transform; ThermalMeshSunTableTests.cpp fences that fold against the direct triangle walk). It is what the material must subtract for the sun pattern to be zero-mean about the
// level (ThermalSurfacePattern.ush, contract section 3 item 2) -- push the wrong mean and the
// surface renders alpha_s * SolarGain_C * (true mean - pushed mean) away from the state the
// solver evolved it to. The S09 pond (a horizontal plane, true mean sin(elev) = 0.934) rendered
// +3.8 C above its solved bulk on the isotropic 0.25 alone.
//
// Every expectation here is ANALYTIC -- worked out from the engine basic shapes' geometry, not
// read off a previous run -- so the test states what the number MUST be rather than what it was:
//   sun toward = (cos30, 0, sin30), i.e. elevation 30 deg along +X.
//   * Plane (/Engine/BasicShapes/Plane): one face, normal +Z, so the mean is sin(30) = 0.5.
//     This is the pond's class, and the reason the S09 L1l referee exists.
//   * Sphere: the projected/total area ratio of a sphere is pi*r^2 / 4*pi*r^2 = 1/4 exactly,
//     independent of the sun -- the isotropic value, which is why 0.25 was ever a default.
//     Tolerance 0.01, not 1e-3, for two reasons and not just the first: the UV tessellation, AND
//     the per-bin Jensen bias (saturate applied AFTER averaging a bin's directions biases a
//     terminator-straddling bin, hence a CURVED mesh, DOWN by an ESTIMATED ~5e-4 at 32x32 bins — not measured).
//   * Cube, axis aligned: six equal faces; only +X (cos30) and +Z (sin30) see the sun, the other
//     four saturate to 0 -> (sin30 + cos30)/6.
//   * The SAME cube yawed 45 deg: the +-X/+-Y normals become (+-1,+-1,0)/sqrt(2); two of them dot
//     to cos30/sqrt(2) and two to 0, +Z still gives sin30 -> (sin30 + sqrt(2)*cos30)/6.
//   * Cube scaled (2,1,1): the faces are no longer equal. With the cube 100 cm on a side, the
//     +-X faces stay 100x100 = A while +-Y and +-Z become 200x100 = 2A, so the total is
//     2A + 2*2A + 2*2A = 10A and only +X (area A) and +Z (area 2A) are lit:
//     (A*cos30 + 2A*sin30) / 10A = (cos30 + 2*sin30)/10. THIS is the case that separates an
//     area-weighted mean from a face-count mean -- both agree on the two cases above.
//   * Cache rebuild: the table is cached per actor on the component's world rotation/scale, so
//     rotating the axis-aligned cube to 45 deg must produce the yawed value on the NEXT call. A
//     cache that ignored the rotation would return the stale axis-aligned number, and a mesh
//     would render the sun pattern of the pose it was bound in.
//   * An actor with no measurable component reports bMeasured=false and the isotropic 0.25 --
//     no silent substitution: the caller can tell a measurement from a fallback.
//
// Added by the review round -- three cases the first pass got wrong:
//   * ISM/HISM INSTANCES. An instanced component renders at its instance transforms and NOT at
//     the component transform, so an ISM carrying the cube at yaw 0 and yaw 45 must report the
//     mean of the two analytic values, (0.2276709 + 0.2874575)/2 = 0.2575642 -- not the
//     component-transform value 0.2276709, which is what folding the component alone gives. M1's
//     Mediterranean scene is instanced foliage nearly throughout, so this is the common path.
//   * HIDDEN components. The thermal swap loop only swaps VISIBLE meshes, so an invisible
//     component renders nothing and is not part of the surface the mean is over. A hidden second
//     cube yawed 45 deg on the actor must leave the axis-aligned mean untouched.
//   * MIRRORED transforms. A negative-determinant scale reverses triangle winding, so the face
//     normal must be negated to stay outward: a plane at scale (-1, 1, 1) is still an up-facing
//     plane and must report sin(elev), not the 0 an inward normal saturates to.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoSplash \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal;Quit" \
//     -TestExit="Automation Test Queue Empty"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Thermal/ThermalEquilibrium.h"   // RS::Thermal::IsotropicPatternMean
#include "Thermal/MeshSunTable.h"          // ResetResolveCache — the signature parts test below
#include "StaticMeshCompiler.h"            // FStaticMeshCompilingManager — its private mesh copy
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalMeshPatternMeanTest,
    "RealisticSensors.Thermal.MeshPatternMean",
    TestFlags)
bool FRSThermalMeshPatternMeanTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World)
    {
        AddError(TEXT("Test fixture provided no UWorld."));
        return false;
    }

    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys)
    {
        AddError(TEXT("UThermalWorldSubsystem not present on the transient test world "
                      "-- nothing below can run."));
        return false;
    }

    // Elevation 30 deg along +X. Every expectation in this file is derived from THIS vector.
    const double Theta = FMath::DegreesToRadians(30.0);
    const double S     = FMath::Sin(Theta);          // 0.5
    const double C     = FMath::Cos(Theta);          // 0.8660254
    const FVector SunDirToward(C, 0.0, S);

    // Spawn an AStaticMeshActor carrying `MeshPath`, at the given rotation and scale.
    // Mobility MUST be Movable BEFORE SetStaticMesh: a spawned AStaticMeshActor's component is
    // Static, and a static component refuses a runtime mesh assignment (warning, no mesh), which
    // would make every measurement below read the no-geometry fallback for the wrong reason.
    auto SpawnMesh = [this, &Fx](const TCHAR* Label, const TCHAR* MeshPath,
                                 const FRotator& Rot, const FVector& Scale) -> AStaticMeshActor*
    {
        UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, MeshPath);
        if (!Mesh)
        {
            AddError(FString::Printf(TEXT("[%s] Could not load '%s'."), Label, MeshPath));
            return nullptr;
        }
        AStaticMeshActor* Actor = Fx.World->SpawnActor<AStaticMeshActor>(FVector::ZeroVector, Rot);
        if (!Actor)
        {
            AddError(FString::Printf(TEXT("[%s] Failed to spawn AStaticMeshActor."), Label));
            return nullptr;
        }
        UStaticMeshComponent* SMC = Actor->GetStaticMeshComponent();
        SMC->SetMobility(EComponentMobility::Movable);
        SMC->SetStaticMesh(Mesh);
        SMC->SetWorldScale3D(Scale);
        if (SMC->GetStaticMesh() != Mesh)
        {
            AddError(FString::Printf(TEXT("[%s] SetStaticMesh did not stick."), Label));
            return nullptr;
        }
        return Actor;
    };

    // One measurement, asserting that it really WAS measured -- an assertion on a value that
    // silently came from the isotropic fallback is a claim about the fallback, not the mesh.
    auto MeasuredMean = [this, Subsys, &SunDirToward](const TCHAR* Label, AActor* Actor) -> double
    {
        bool bMeasured = false;
        const float Mean = Subsys->ComputeActorSunPatternMean(Actor, SunDirToward, &bMeasured);
        if (!bMeasured)
        {
            AddError(FString::Printf(
                TEXT("[%s] ComputeActorSunPatternMean reported bMeasured=false -- the mesh had no "
                     "usable sun table (ADR-0038), so %.4f is the isotropic fallback, not a measurement."),
                Label, Mean));
        }
        return (double)Mean;
    };

    // --- Plane: one face, +Z. The S09 pond's class. -----------------------------------------
    if (AStaticMeshActor* PlaneActor = SpawnMesh(TEXT("plane"), TEXT("/Engine/BasicShapes/Plane.Plane"),
                                                 FRotator::ZeroRotator, FVector(1.0)))
    {
        TestNearlyEqual(TEXT("plane: mean == sin(elev)"),
                        MeasuredMean(TEXT("plane"), PlaneActor), S, 1.e-3);
    }
    else { return false; }

    // --- Sphere: exactly 1/4 by projected/total area, for ANY sun. The isotropic case. -------
    if (AStaticMeshActor* SphereActor = SpawnMesh(TEXT("sphere"), TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                                  FRotator::ZeroRotator, FVector(1.0)))
    {
        TestNearlyEqual(TEXT("sphere: mean == 0.25 (tessellation tolerance)"),
                        MeasuredMean(TEXT("sphere"), SphereActor),
                        (double)RS::Thermal::IsotropicPatternMean, 1.e-2);
    }
    else { return false; }

    // --- Cube, axis aligned: (sin + cos)/6 ---------------------------------------------------
    AStaticMeshActor* CubeActor = SpawnMesh(TEXT("cube"), TEXT("/Engine/BasicShapes/Cube.Cube"),
                                            FRotator::ZeroRotator, FVector(1.0));
    if (!CubeActor) { return false; }
    const double CubeExpected = (S + C) / 6.0;
    TestNearlyEqual(TEXT("cube (axis-aligned): mean == (sin+cos)/6"),
                    MeasuredMean(TEXT("cube"), CubeActor), CubeExpected, 1.e-3);

    // --- The same cube yawed 45 deg: (sin + sqrt(2)*cos)/6 -----------------------------------
    const double YawedExpected = (S + UE_SQRT_2 * C) / 6.0;
    if (AStaticMeshActor* YawedActor = SpawnMesh(TEXT("cube yaw45"), TEXT("/Engine/BasicShapes/Cube.Cube"),
                                                 FRotator(0.0, 45.0, 0.0), FVector(1.0)))
    {
        TestNearlyEqual(TEXT("cube (yaw 45): mean == (sin + sqrt2*cos)/6"),
                        MeasuredMean(TEXT("cube yaw45"), YawedActor), YawedExpected, 1.e-3);
    }
    else { return false; }

    // --- Cube scaled (2,1,1): the AREA weighting, which a face-count mean gets wrong ---------
    // Faces: +-X stay A = 100x100; +-Y and +-Z become 2A = 200x100. Total 10A. Lit: +X (A, cos)
    // and +Z (2A, sin) -> (cos + 2*sin)/10. A face-count mean would still say (sin+cos)/6.
    if (AStaticMeshActor* ScaledActor = SpawnMesh(TEXT("cube 2x1x1"), TEXT("/Engine/BasicShapes/Cube.Cube"),
                                                  FRotator::ZeroRotator, FVector(2.0, 1.0, 1.0)))
    {
        TestNearlyEqual(TEXT("cube (scale 2,1,1): mean == (cos + 2sin)/10"),
                        MeasuredMean(TEXT("cube 2x1x1"), ScaledActor), (C + 2.0 * S) / 10.0, 1.e-3);
    }
    else { return false; }

    // --- Cache rebuild on a ROTATION -------------------------------------------------------
    // The axis-aligned cube above is already cached. Yaw it 45 deg and ask again: the table is
    // keyed on the component's world rotation/scale, so it must rebuild and report the yawed
    // value. A cache that keyed on the actor alone would return CubeExpected here, and every
    // moved mesh in a scene would render the sun pattern of the pose it was first measured in.
    CubeActor->GetStaticMeshComponent()->SetWorldRotation(FRotator(0.0, 45.0, 0.0));
    const double AfterRotate = MeasuredMean(TEXT("cube after rotate"), CubeActor);
    TestNearlyEqual(TEXT("cube after 45 deg yaw: the cache rebuilt (mean == the yawed value)"),
                    AfterRotate, YawedExpected, 1.e-3);
    TestTrue(TEXT("cube after 45 deg yaw: the mean actually MOVED off the axis-aligned value"),
             FMath::Abs(AfterRotate - CubeExpected) > 1.e-3);

    // --- MIRRORED transform: a plane at scale (-1,1,1) is still up-facing --------------------
    // A negative-determinant scale reverses triangle winding, so the raw cross product points
    // DOWN and saturates to 0. The mean must still be sin(elev): the mesh a camera sees is an
    // up-facing plane either way. Red before the negation went in -- this read exactly 0.
    if (AStaticMeshActor* MirroredPlane = SpawnMesh(TEXT("plane mirrored"),
                                                    TEXT("/Engine/BasicShapes/Plane.Plane"),
                                                    FRotator::ZeroRotator, FVector(-1.0, 1.0, 1.0)))
    {
        TestNearlyEqual(TEXT("plane scaled (-1,1,1): mean == sin(elev), not 0"),
                        MeasuredMean(TEXT("plane mirrored"), MirroredPlane), S, 1.e-3);
    }
    else { return false; }

    // --- HIDDEN components are not on the rendered surface ----------------------------------
    // The thermal swap loop swaps materials on VISIBLE meshes only (ThermalSensor.cpp, the swap loop's `!Mesh->IsVisible()` skip), so
    // an invisible component contributes no pixels and must contribute no area here either. The
    // hidden cube is YAWED 45 deg so that counting it would be visible in the number: it would
    // pull the axis-aligned 0.2277 to the two-pose mean 0.2576. Red before the skip went in.
    if (AStaticMeshActor* HiddenHost = SpawnMesh(TEXT("hidden host"), TEXT("/Engine/BasicShapes/Cube.Cube"),
                                                 FRotator::ZeroRotator, FVector(1.0)))
    {
        const double VisibleOnly = MeasuredMean(TEXT("hidden host (before)"), HiddenHost);
        TestNearlyEqual(TEXT("hidden host: the visible cube alone reads (sin+cos)/6"),
                        VisibleOnly, CubeExpected, 1.e-3);

        UStaticMeshComponent* HiddenSMC =
            NewObject<UStaticMeshComponent>(HiddenHost, TEXT("HiddenCube"));
        HiddenSMC->SetupAttachment(HiddenHost->GetRootComponent());
        HiddenSMC->SetMobility(EComponentMobility::Movable);
        HiddenSMC->RegisterComponent();
        HiddenSMC->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
        HiddenSMC->SetWorldRotation(FRotator(0.0, 45.0, 0.0));
        HiddenSMC->SetVisibility(false);
        if (!HiddenSMC->GetStaticMesh() || HiddenSMC->IsVisible())
        {
            AddError(TEXT("[hidden] the second component did not take its mesh, or is still "
                          "visible -- the assertion below would pass for the wrong reason."));
        }
        TestNearlyEqual(TEXT("hidden cube (yaw 45) added: the mean does NOT move"),
                        MeasuredMean(TEXT("hidden host (after)"), HiddenHost), VisibleOnly, 1.e-3);
    }
    else { return false; }

    // --- ISM/HISM: the mean is over the INSTANCES, not the component transform ---------------
    // An instanced component renders nothing at its own transform. Two instances of the cube, at
    // yaw 0 and yaw 45, have equal area, so the area-weighted mean is the mean of the two analytic
    // values: (0.2276709 + 0.2874575)/2 = 0.2575642. Folding the component transform alone gives
    // 0.2276709 -- which is what this read before the instance loop went in (red first). M1's
    // scene is instanced foliage nearly throughout, so this is not a corner case.
    {
        UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
        AActor* IsmActor = CubeMesh ? Fx.World->SpawnActor<AActor>() : nullptr;
        if (!IsmActor)
        {
            AddError(TEXT("[ism] could not spawn the instanced-component host."));
            return false;
        }
        UInstancedStaticMeshComponent* ISMC =
            NewObject<UInstancedStaticMeshComponent>(IsmActor, TEXT("IsmCubes"));
        IsmActor->SetRootComponent(ISMC);
        ISMC->SetMobility(EComponentMobility::Movable);
        ISMC->RegisterComponent();
        ISMC->SetStaticMesh(CubeMesh);
        // Separated in X only -- translation cannot change a normal distribution, and the fence is
        // the POSE mix, not the layout.
        ISMC->AddInstance(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector(1.0)));
        ISMC->AddInstance(FTransform(FRotator(0.0, 45.0, 0.0), FVector(500.0, 0.0, 0.0), FVector(1.0)));
        if (ISMC->GetInstanceCount() != 2)
        {
            AddError(FString::Printf(TEXT("[ism] expected 2 instances, got %d."),
                                     ISMC->GetInstanceCount()));
            return false;
        }

        const double TwoInstanceExpected = 0.5 * (CubeExpected + YawedExpected);   // 0.2575642
        const double TwoInstanceMean = MeasuredMean(TEXT("ism 2 instances"), IsmActor);
        TestNearlyEqual(TEXT("ISM (cube at yaw 0 + yaw 45): mean == the mean of the two poses"),
                        TwoInstanceMean, TwoInstanceExpected, 1.e-3);
        TestTrue(TEXT("ISM: the mean is NOT the component-transform value (instances were folded)"),
                 FMath::Abs(TwoInstanceMean - CubeExpected) > 1.e-3);

        // A THIRD instance must move it again -- otherwise the signature is not counting
        // instances and a foliage actor would keep the table it was first measured with.
        ISMC->AddInstance(FTransform(FRotator(0.0, 45.0, 0.0), FVector(1000.0, 0.0, 0.0), FVector(1.0)));
        const double ThreeInstanceMean = MeasuredMean(TEXT("ism 3 instances"), IsmActor);
        TestNearlyEqual(TEXT("ISM + a third instance (yaw 45): mean == (1 axis-aligned + 2 yawed)/3"),
                        ThreeInstanceMean, (CubeExpected + 2.0 * YawedExpected) / 3.0, 1.e-3);
        TestTrue(TEXT("ISM: adding an instance rebuilt the cached table (the mean moved)"),
                 FMath::Abs(ThreeInstanceMean - TwoInstanceMean) > 1.e-3);
    }

    // --- An EMPTY instanced component moves nothing -----------------------
    // An ISM with zero instances renders nothing and folds nothing, so adding or removing one must
    // not rebuild the cached table. M1's Landscape_2 carries dozens of grass ISMs with
    // GetInstanceCount() == 0 whose SET changes as the camera moves; before the fix each change
    // rebuilt a 2.87M-triangle table on every capture (~130 ms) for a bit-identical result.
    // RED (fix reverted, 2026-09-26): Rebuilds == 1 after the empty component was added, and after it
    // was removed.
    {
        UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
        AStaticMeshActor* Host = CubeMesh
            ? SpawnMesh(TEXT("empty-ism host"), TEXT("/Engine/BasicShapes/Cube.Cube"),
                        FRotator::ZeroRotator, FVector(1.0))
            : nullptr;
        if (!Host)
        {
            AddError(TEXT("[empty-ism] could not spawn the host cube."));
            return false;
        }
        const double Before = MeasuredMean(TEXT("empty-ism host"), Host);   // builds the table
        Subsys->ConsumePatternMeanCost();

        auto AddIsm = [Host, CubeMesh](const TCHAR* Name) -> UInstancedStaticMeshComponent*
        {
            UInstancedStaticMeshComponent* Ism = NewObject<UInstancedStaticMeshComponent>(Host, Name);
            Ism->SetMobility(EComponentMobility::Movable);
            Ism->SetupAttachment(Host->GetRootComponent());
            Host->AddInstanceComponent(Ism);
            Ism->RegisterComponent();
            Ism->SetStaticMesh(CubeMesh);
            return Ism;
        };

        UInstancedStaticMeshComponent* Empty = AddIsm(TEXT("EmptyIsm"));
        TestEqual(TEXT("[empty-ism] the added component has zero instances"), Empty->GetInstanceCount(), 0);
        const double WithEmpty = MeasuredMean(TEXT("empty-ism added"), Host);
        const UThermalWorldSubsystem::FPatternMeanCost AddCost = Subsys->ConsumePatternMeanCost();
        TestEqual(TEXT("[empty-ism] adding an EMPTY instanced component does NOT rebuild the table"),
                  AddCost.Rebuilds, 0);
        TestTrue(TEXT("[empty-ism] ...and the mean is bit-identical"), WithEmpty == Before);

        // Same component, 0 -> 1 instance: it is geometry now, so the table MUST rebuild and move
        // (a yawed cube beside an axis-aligned one) — or the skip is too broad.
        const FTransform Yawed(FRotator(0.0, 45.0, 0.0), FVector(500.0, 0.0, 0.0), FVector(1.0));
        Empty->AddInstance(Yawed, /*bWorldSpace*/ true);
        const double WithOne = MeasuredMean(TEXT("empty-ism given one instance"), Host);
        TestEqual(TEXT("[empty-ism] the same component given ONE instance rebuilds the table"),
                  Subsys->ConsumePatternMeanCost().Rebuilds, 1);
        TestTrue(TEXT("[empty-ism] ...and moves the mean"), FMath::Abs(WithOne - Before) > 1.e-3);

        // ...and back, 1 -> 0: a rebuild (the geometry changed), landing bit-for-bit on the table the
        // host alone gave — so skipping an empty component equals folding it.
        Empty->ClearInstances();
        const double Cleared = MeasuredMean(TEXT("empty-ism cleared"), Host);
        TestEqual(TEXT("[empty-ism] ClearInstances() rebuilds the table"),
                  Subsys->ConsumePatternMeanCost().Rebuilds, 1);
        TestTrue(TEXT("[empty-ism] ...and the mean is bit-identical to the host alone"), Cleared == Before);

        Empty->DestroyComponent();
        const double Removed = MeasuredMean(TEXT("empty-ism removed"), Host);
        TestEqual(TEXT("[empty-ism] removing the (empty) component does NOT rebuild"),
                  Subsys->ConsumePatternMeanCost().Rebuilds, 0);
        TestTrue(TEXT("[empty-ism] ...and the mean is still bit-identical"), Removed == Before);

        // A second component, born with an instance, then cleared: the same two transitions.
        UInstancedStaticMeshComponent* Filled = AddIsm(TEXT("FilledIsm"));
        Filled->AddInstance(Yawed, /*bWorldSpace*/ true);
        const double WithFilled = MeasuredMean(TEXT("filled-ism added"), Host);
        TestEqual(TEXT("[empty-ism] control: an ISM WITH an instance rebuilds the table"),
                  Subsys->ConsumePatternMeanCost().Rebuilds, 1);
        TestTrue(TEXT("[empty-ism] control: ...and moves the mean"), FMath::Abs(WithFilled - Before) > 1.e-3);
        Filled->ClearInstances();
        const double FilledCleared = MeasuredMean(TEXT("filled-ism cleared"), Host);
        TestEqual(TEXT("[empty-ism] Filled->ClearInstances() rebuilds the table"),
                  Subsys->ConsumePatternMeanCost().Rebuilds, 1);
        TestTrue(TEXT("[empty-ism] ...and the mean is bit-identical to the host alone"), FilledCleared == Before);

        // A FORCED rebuild of the unchanged geometry equals the cached table: rotate the host away
        // and back (two rebuilds), and the rebuilt table's mean is the cached one, bit for bit.
        UStaticMeshComponent* HostSMC = Host->GetStaticMeshComponent();
        const FRotator HostRot = HostSMC->GetComponentRotation();
        HostSMC->SetWorldRotation(HostRot + FRotator(0.0, 30.0, 0.0));
        MeasuredMean(TEXT("host rotated away"), Host);
        HostSMC->SetWorldRotation(HostRot);
        const double Rebuilt = MeasuredMean(TEXT("host rotated back"), Host);
        TestEqual(TEXT("[empty-ism] rotating away and back forced two rebuilds"),
                  Subsys->ConsumePatternMeanCost().Rebuilds, 2);
        TestTrue(TEXT("[empty-ism] a forced rebuild equals the cached table, bit for bit"), Rebuilt == Before);
    }

    // --- Negative control: nothing measurable -> the isotropic fallback, reported as such ----
    AActor* Bare = Fx.World->SpawnActor<AActor>();
    if (!Bare)
    {
        AddError(TEXT("Failed to spawn the bare control actor."));
        return false;
    }
    bool bBareMeasured = true;
    const float BareMean = Subsys->ComputeActorSunPatternMean(Bare, SunDirToward, &bBareMeasured);
    TestFalse(TEXT("no static-mesh geometry: bMeasured is FALSE"), bBareMeasured);
    TestNearlyEqual(TEXT("no static-mesh geometry: the isotropic 0.25 is returned"),
                    BareMean, RS::Thermal::IsotropicPatternMean, 1.e-6f);

    // Null actor: the same fallback, not a crash.
    bool bNullMeasured = true;
    const float NullMean = Subsys->ComputeActorSunPatternMean(nullptr, SunDirToward, &bNullMeasured);
    TestFalse(TEXT("null actor: bMeasured is FALSE"), bNullMeasured);
    TestNearlyEqual(TEXT("null actor: the isotropic 0.25 is returned"),
                    NullMean, RS::Thermal::IsotropicPatternMean, 1.e-6f);

    return true;
}

// The signature's kept parts (FMeshSigPart, FInstanceSigPart): an actor that did not change makes no part again and
// rebuilds nothing, and each thing the signature reads still rebuilds the table when it changes and only then. The
// count of parts made again (FPatternMeanCost::SigPartsMade) is the fence on the speed; the rebuild count and the
// mean, bit for bit, are the fence on the output. Named apart from MeshPatternMean: a test whose name is another's
// group path is dropped silently.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalPatternMeanSignaturePartsTest,
    "RealisticSensors.Thermal.PatternMeanSignatureParts",
    TestFlags)
bool FRSThermalPatternMeanSignaturePartsTest::RunTest(const FString& Parameters)
{
    namespace MeshSun = RS::Thermal::MeshSun;
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    if (!Subsys || !Cube)
    {
        AddError(TEXT("no thermal subsystem or no engine cube: nothing below can run."));
        return false;
    }
    const double Theta = FMath::DegreesToRadians(30.0);
    const FVector SunDirToward(FMath::Cos(Theta), 0.0, FMath::Sin(Theta));

    // A private copy of the cube, so that it can be renamed; built as the sun table tests build theirs.
    UStaticMesh* Dup = DuplicateObject<UStaticMesh>(Cube, GetTransientPackage(),
        MakeUniqueObjectName(GetTransientPackage(), UStaticMesh::StaticClass(), TEXT("RsSigPartsCube")));
    TStrongObjectPtr<UStaticMesh> KeepDup(Dup);
    Dup->Build(/*bInSilent*/ true);
    FStaticMeshCompilingManager::Get().FinishCompilation({ Dup });

    // One actor: a static component on the copy, and an instanced component of the engine cube with two instances.
    AActor* Host = Fx.World->SpawnActor<AActor>();
    if (!Host) { AddError(TEXT("could not spawn the host.")); return false; }
    UStaticMeshComponent* Body = NewObject<UStaticMeshComponent>(Host, TEXT("Body"));
    Host->SetRootComponent(Body);
    Body->SetMobility(EComponentMobility::Movable);
    Body->RegisterComponent();
    Body->SetStaticMesh(Dup);
    UInstancedStaticMeshComponent* Ism = NewObject<UInstancedStaticMeshComponent>(Host, TEXT("Cubes"));
    Ism->SetMobility(EComponentMobility::Movable);
    Ism->SetupAttachment(Body);
    Host->AddInstanceComponent(Ism);
    Ism->RegisterComponent();
    Ism->SetStaticMesh(Cube);
    Ism->AddInstance(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector(1.0)));
    Ism->AddInstance(FTransform(FRotator(0.0, 45.0, 0.0), FVector(500.0, 0.0, 0.0), FVector(1.0)));
    if (Body->GetStaticMesh() != Dup || Ism->GetInstanceCount() != 2)
    {
        AddError(TEXT("the host's components did not take their meshes or instances."));
        return false;
    }

    auto Measure = [this, Subsys, Host, &SunDirToward](const TCHAR* Label) -> float
    {
        bool bMeasured = false;
        const float Mean = Subsys->ComputeActorSunPatternMean(Host, SunDirToward, &bMeasured);
        if (!bMeasured) { AddError(FString::Printf(TEXT("[%s] not measured."), Label)); }
        return Mean;
    };

    Subsys->ConsumePatternMeanCost();
    const float First = Measure(TEXT("first"));
    UThermalWorldSubsystem::FPatternMeanCost Cost = Subsys->ConsumePatternMeanCost();
    TestEqual(TEXT("first call: the table is built"), Cost.Rebuilds, 1);
    TestEqual(TEXT("first call: three parts made (two meshes, one instance set)"), Cost.SigPartsMade, 3);

    const float Again = Measure(TEXT("again"));
    Cost = Subsys->ConsumePatternMeanCost();
    TestEqual(TEXT("unchanged: no rebuild"), Cost.Rebuilds, 0);
    TestEqual(TEXT("unchanged: no part made again"), Cost.SigPartsMade, 0);
    TestTrue(TEXT("unchanged: the mean is bit-identical"), Again == First);

    // An instance MOVED (translation only): its bytes changed, so its part is made again, but the quantised poses
    // did not, so the table is not rebuilt (as before the parts: translation is not in the signature).
    Ism->UpdateInstanceTransform(1, FTransform(FRotator(0.0, 45.0, 0.0), FVector(900.0, 0.0, 0.0), FVector(1.0)),
                                 /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ true);
    const float Moved = Measure(TEXT("moved"));
    Cost = Subsys->ConsumePatternMeanCost();
    TestEqual(TEXT("instance moved: its part is made again"), Cost.SigPartsMade, 1);
    TestEqual(TEXT("instance moved: no rebuild"), Cost.Rebuilds, 0);
    TestTrue(TEXT("instance moved: the mean is bit-identical"), Moved == First);

    // An instance ROTATED: the table is rebuilt and the mean moves (yaw 45 -> yaw 0: two axis-aligned cubes).
    Ism->UpdateInstanceTransform(1, FTransform(FRotator::ZeroRotator, FVector(900.0, 0.0, 0.0), FVector(1.0)),
                                 /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ true);
    const float Rotated = Measure(TEXT("rotated"));
    Cost = Subsys->ConsumePatternMeanCost();
    TestEqual(TEXT("instance rotated: its part is made again"), Cost.SigPartsMade, 1);
    TestEqual(TEXT("instance rotated: the table is rebuilt"), Cost.Rebuilds, 1);
    TestTrue(TEXT("instance rotated: the mean moves"), FMath::Abs(Rotated - First) > 1.e-3f);

    // An instance's SCALE changed: rebuilt.
    Ism->UpdateInstanceTransform(1, FTransform(FRotator::ZeroRotator, FVector(900.0, 0.0, 0.0), FVector(2.0, 1.0, 1.0)),
                                 /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ true);
    Measure(TEXT("scaled"));
    Cost = Subsys->ConsumePatternMeanCost();
    TestEqual(TEXT("instance scaled: the table is rebuilt"), Cost.Rebuilds, 1);

    // The mesh RENAMED: its path is in the signature, so its part is made again and the table is rebuilt; the
    // geometry is the same, so the mean is too.
    const float BeforeRename = Measure(TEXT("before rename"));
    Subsys->ConsumePatternMeanCost();
    Dup->Rename(*MakeUniqueObjectName(GetTransientPackage(), UStaticMesh::StaticClass(), TEXT("RsSigPartsRenamed")).ToString(),
                nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
    const float Renamed = Measure(TEXT("renamed"));
    Cost = Subsys->ConsumePatternMeanCost();
    TestEqual(TEXT("mesh renamed: its part is made again"), Cost.SigPartsMade, 1);
    TestEqual(TEXT("mesh renamed: the table is rebuilt"), Cost.Rebuilds, 1);
    TestTrue(TEXT("mesh renamed: the mean is bit-identical"), Renamed == BeforeRename);

    // The resolver's cache RESET (as after a bake): both mesh parts are asked again; nothing they hold changed, so
    // nothing is rebuilt.
    MeshSun::ResetResolveCache();
    const float AfterReset = Measure(TEXT("after reset"));
    Cost = Subsys->ConsumePatternMeanCost();
    TestEqual(TEXT("resolver reset: both mesh parts made again"), Cost.SigPartsMade, 2);
    TestEqual(TEXT("resolver reset: no rebuild"), Cost.Rebuilds, 0);
    TestTrue(TEXT("resolver reset: the mean is bit-identical"), AfterReset == BeforeRename);

    // The body HIDDEN: it leaves the signature; rebuilt, as before.
    Body->SetVisibility(false, /*bPropagateToChildren*/ false);
    Measure(TEXT("body hidden"));
    Cost = Subsys->ConsumePatternMeanCost();
    TestEqual(TEXT("component hidden: the table is rebuilt"), Cost.Rebuilds, 1);
    TestEqual(TEXT("component hidden: no part made"), Cost.SigPartsMade, 0);

    // The copy's render data REBUILT with new geometry (an editor rebake): its part is made again and the table
    // is rebuilt.
    Body->SetVisibility(true, /*bPropagateToChildren*/ false);
    Measure(TEXT("body shown"));
    Subsys->ConsumePatternMeanCost();
    Dup->GetSourceModel(0).BuildSettings.BuildScale3D = FVector(2.0, 1.0, 1.0);
    Dup->Build(/*bInSilent*/ true);
    FStaticMeshCompilingManager::Get().FinishCompilation({ Dup });
    Measure(TEXT("rebuilt mesh"));
    Cost = Subsys->ConsumePatternMeanCost();
    TestEqual(TEXT("mesh render data rebuilt: its part is made again"), Cost.SigPartsMade, 1);
    TestEqual(TEXT("mesh render data rebuilt: the table is rebuilt"), Cost.Rebuilds, 1);

    // A BATCH (one capture's push): the signature the parallel pass made is the one the call would have made.
    const float Outside = Measure(TEXT("before batch"));
    Subsys->ConsumePatternMeanCost();
    const AActor* BatchActors[] = { Host };
    {
        const UThermalWorldSubsystem::FPatternMeanBatch Batch(Subsys);
        Subsys->PrepareActorSignatures(BatchActors);
        const float InBatch = Measure(TEXT("batch"));
        Cost = Subsys->ConsumePatternMeanCost();
        TestEqual(TEXT("batch, unchanged: no rebuild"), Cost.Rebuilds, 0);
        TestEqual(TEXT("batch, unchanged: no part made"), Cost.SigPartsMade, 0);
        TestTrue(TEXT("batch, unchanged: the mean is bit-identical"), InBatch == Outside);
    }
    // Changed between two batches: the parallel pass leaves the actor to its call, which makes the part and
    // rebuilds, as outside a batch.
    Ism->UpdateInstanceTransform(1, FTransform(FRotator(0.0, 45.0, 0.0), FVector(900.0, 0.0, 0.0), FVector(1.0)),
                                 /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ true);
    {
        const UThermalWorldSubsystem::FPatternMeanBatch Batch(Subsys);
        Subsys->PrepareActorSignatures(BatchActors);
        const float Changed = Measure(TEXT("batch after a change"));
        Cost = Subsys->ConsumePatternMeanCost();
        TestEqual(TEXT("batch, instance rotated: its part is made"), Cost.SigPartsMade, 1);
        TestEqual(TEXT("batch, instance rotated: the table is rebuilt"), Cost.Rebuilds, 1);
        TestTrue(TEXT("batch, instance rotated: the mean moves"), FMath::Abs(Changed - Outside) > 1.e-3f);
    }

    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
