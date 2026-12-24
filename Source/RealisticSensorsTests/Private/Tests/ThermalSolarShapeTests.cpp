// ThermalSolarShapeTests.cpp -- the fence for ADR-0027: a LEVEL's solar share is the mean
// incidence of the surface that KEY owns, not a face-up sheet's -- and, since decision 2b, a
// class/type MEMBER owns its own level rather than a share of a class mean: measured if its shape can
// be, the isotropic 0.25 of a ball if it cannot (amended 2026-12-24).
//
// Before ADR-0027 every level took `DeltaSolar_C = gain * alpha * SunVis * sin(elev)^k` -- the
// mean incidence of a horizontal plane, handed to every shape alike, so a ball and a sheet of the
// same material in the same sun read the SAME level. The share is now
//   `gain * alpha * SunVis * m * sin(elev)^(k-1)`
// with `m = E[saturate(N.Sun)]` over the key's own surface (the same number the PATTERN push uses
// for that surface, so the pattern stays zero-mean about the level -- ADR-0026 section 2).
//
// DECISION 2b (2026-09-14), which these tests were rewritten for. The first cut of the shared-key
// half took the AREA-WEIGHTED mean of a class's members. It shipped and then failed on S14: its
// Stone type holds a sphere and a 30 x 24 m wall behind the camera, the wall's area dominates,
// and the sphere rendered at the WALL's level (+0.737 C residual once the azimuth swept). So the
// class mean is RETIRED: a member gets its own key (`FThermalLevelKey::Actor`), its own level, and
// its own MID; the pooled class/type key stays behind as the FLAT level of what has no actor.
//
// Every expectation here is ANALYTIC, worked out from the geometry, never read off a run --
// because ADR-0027 moves ABSOLUTES that nothing in the engine can referee
// (no ground-truth thermal dataset exists). What CAN be refereed is a RELATIONSHIP:
//
//   1. BALL vs SHEET. A sphere and a plane of the same TYPE must not read the same DeltaSolar_C,
//      and the ratio must be the geometric `0.25 : sin(elev)` -- the whole claim of the ADR in one
//      number, at two elevations so it cannot be an accident of one sun. Since 2b this is asserted
//      between two MEMBER keys of ONE type, which is the exact case that used to be impossible.
//   2. THE POOLED KEY IS FLAT, and SAYS SO -- even with measurable actors of that type in the
//      world. It is no longer a reduction over anything: it is the level of what draws through the
//      pooled set with no actor of its own. A flat m is numerically identical to the old behaviour, so without
//      `bShapeMeasured` a key that should have been shaped and was not is indistinguishable from
//      one that is correctly flat (the plausible number is the dangerous one).
//   3. THE IDENTITY. For m == sin(elev) the new product `m * sin^(k-1)` equals the old `sin^k` to
//      1e-6. This is why ThermalEquilibriumGoldenTests.cpp (all flat scenarios) is unchanged and
//      was not touched: the ADR is a no-op on flat geometry BY CONSTRUCTION.
//   4. THE AMBIENT KEY is flat by DESIGN (ADR-0027 decision 2) -- its members would be every
//      untagged mesh in the world, and since 2b that would be a level AND a MID each. Fenced so
//      the exemption stays deliberate.
//   5. MINTING, LIFETIME and the WIRE (2b): who gets a member key, who does not, that the member
//      MID renders about its own level's m, that a pin outranks the sweep, and that `get_levels`
//      carries the actor.
//
// HOW THE MINT IS DRIVEN HERE. `EnsureMemberMID` is called from the capture's resolve walk, which needs
// a render target and a rendering world a transient NullRHI test world has not got. The member
// tests therefore drive that ONE function directly, with a pooled MID obtained from
// `GetOrCreateInlineMID` -- an inline override is a per-material-VALUE Type key (ADR-0022), so it
// is a pooled class/type key in every respect the mint cares about, and it needs no library or
// palette asset. What is NOT covered here, stated rather than left to be discovered: that the
// capture walk actually CALLS EnsureMemberMID for every visible slot, with the right pooled key
// and the right `bActorBound`. That is a sensor-lifecycle fact the S07 (six rocks, class scope),
// S13 (skeletal, type scope) and S14 (sphere, library type) stage runs exercise against a real
// renderer.
//
// UNRUN HERE, named rather than left to be discovered:
//   * The LANDSCAPE key's m. It needs a real Landscape actor with collision under the grid, which
//     a transient test world has not got; ComputeLevelSolarShapeFactor would take its no-terrain
//     fallback and the test would assert the fallback, not the measurement. Covered instead by
//     S07 (relief, occlusion off in the sensor) and S14 (a flat plane, whose m must come back as
//     sin(elev) exactly -- the plane invariant), both of which read the number out of the engine.
//
// RED-FIRST (ADR-0027 2b, 2026-09-14). Every assertion below was run against a build with the
// mechanism disabled at three sites -- `EnsureMemberMID` returning nullptr before it mints,
// `ComputeLevelSolarShapeFactor` treating a member key as pooled (flat), and `get_thermal_levels`
// not emitting `actor` -- i.e. the pre-2b behaviour with the new key field present. The measured
// failures are recorded at each test's own header.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoSplash \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal;Quit" \
//     -TestExit="Automation Test Queue Empty"

#include "Misc/AutomationTest.h"
#include "Control/SensorWorldSubsystem.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"            // InvokeMethod -- the get_levels / pin wire tests
#include "Control/ThermalEnvironment.h"        // UThermalClimateProfile -- one authored solar gain
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Dom/JsonObject.h"
#include "Thermal/ThermalEquilibrium.h"        // RS::Thermal::IsotropicPatternMean
#include "Thermal/ThermalLevelRegistry.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Thermal/ThermalLevelKeys.h"
#include "Materials/MaterialInstanceDynamic.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The sun's own component, pitched so `toward the sun` sits at `ElevDeg` above the horizon.
     *  RS reads elevation from the thermal COMPONENT's own -X (GetEffectiveDirectionOrPosition =
     *  -GetForwardVector), and an instance component registered without an attach parent does NOT
     *  inherit the actor's transform -- so the rotation goes on the COMPONENT.
     *  Pitch -90 puts forward at -Z, hence toward-sun at +Z (overhead); pitch -(ElevDeg) puts it
     *  at ElevDeg above the horizon along +X. */
    UThermalObjectComponent* SpawnSun(UWorld* World, float ElevDeg)
    {
        AActor* SunActor = World->SpawnActor<AActor>();
        UThermalObjectComponent* Sun = NewObject<UThermalObjectComponent>(SunActor);
        Sun->Shape         = EThermalSourceShape::Directional;
        Sun->Temperature_C = 5500.0f;
        Sun->bSkipDynamics = true;
        SunActor->AddInstanceComponent(Sun);
        Sun->RegisterComponent();
        Sun->SetWorldRotation(FRotator(-ElevDeg, 0.0f, 0.0f));
        return Sun;
    }

    /** Spawn a static-mesh actor. Mobility MUST be Movable BEFORE SetStaticMesh: a spawned
     *  AStaticMeshActor's component is Static and refuses a runtime mesh assignment, which would
     *  silently make every measurement read the no-geometry fallback for the wrong reason. */
    AStaticMeshActor* SpawnMesh(UWorld* World, const TCHAR* MeshPath, const FVector& Scale,
                                const FVector& Location = FVector::ZeroVector)
    {
        UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, MeshPath);
        if (!Mesh) { return nullptr; }
        AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(Location, FRotator::ZeroRotator);
        if (!Actor) { return nullptr; }
        UStaticMeshComponent* SMC = Actor->GetStaticMeshComponent();
        SMC->SetMobility(EComponentMobility::Movable);
        SMC->SetStaticMesh(Mesh);
        SMC->SetWorldScale3D(Scale);
        return (SMC->GetStaticMesh() == Mesh) ? Actor : nullptr;
    }

    FMaterialThermal MakeMat(float Alpha)
    {
        FMaterialThermal Mat;
        Mat.SolarAbsorptivity = Alpha;
        Mat.Emissivity        = 0.95f;
        Mat.SkyViewFactor     = 1.0f;
        return Mat;
    }

    /** The POOLED type key, registered as BuildMaterialTypeMIDs would register it. */
    FThermalLevelKey MakePooledTypeLevel(UThermalWorldSubsystem& Subsys, const TCHAR* Name, float Alpha)
    {
        FThermalLevelKey Key;
        Key.Scope = EThermalLevelScope::Type;
        Key.Name  = FName(Name);
        Subsys.RegisterLevel(Key, MakeMat(Alpha), FVector::ZeroVector);
        return Key;
    }

    /** The MEMBER key of that type for one actor, registered as EnsureMemberMID registers it:
     *  the TYPE's material bundle, probed at the actor (ADR-0027 2b). */
    FThermalLevelKey MakeMemberTypeLevel(UThermalWorldSubsystem& Subsys, const FThermalLevelKey& Pooled,
                                         AActor* Actor, float Alpha)
    {
        const FThermalLevelKey Key = RS::Thermal::MakeMemberKey(Pooled, Actor);
        Subsys.RegisterLevel(Key, MakeMat(Alpha), Actor->GetActorLocation());
        return Key;
    }
}

// ---------------------------------------------------------------------------------------------
// 1 -- ball vs sheet AS TWO MEMBERS OF ONE TYPE, the pooled key's flatness, and the flat identity
// ---------------------------------------------------------------------------------------------
// RED (mechanism disabled, 2026-09-14): with a member key resolved as pooled, both members return
// the flat sin(elev) and the ball:sheet ratio is 1.0 against an expected 0.25/sin(elev) -- at
// elev 90 the two DeltaSolar_C values are identical, which is the pre-ADR-0027 world this whole
// file exists to keep out.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeBallVsSheetTest,
    "RealisticSensors.Thermal.SolarShape.BallVsSheet",
    TestFlags)
bool FRSThermalSolarShapeBallVsSheetTest::RunTest(const FString& Parameters)
{
    // Two elevations, so the relationship cannot be an accident of one sun geometry. 90 deg is the
    // easy one (sin = 1); 35 deg is off any round number.
    for (const float ElevDeg : { 90.0f, 35.0f })
    {
        RealisticSensorsTests::FControllerFixture Inner;
        if (!Inner.World) { AddError(TEXT("inner fixture had no world")); return false; }
        UThermalWorldSubsystem* S = Inner.World->GetSubsystem<UThermalWorldSubsystem>();
        if (!S) { AddError(TEXT("inner fixture had no thermal subsystem")); return false; }

        SpawnSun(Inner.World, ElevDeg);
        const float SinElev = FMath::Sin(FMath::DegreesToRadians(ElevDeg));
        const float K       = S->SolarElevationExponent;

        // ---- 3. THE IDENTITY: m * sin^(k-1) == sin^k for a face-up plane -----------------
        // This is the reason ThermalEquilibriumGoldenTests.cpp is untouched and must stay green:
        // every golden scenario is flat, so the ADR is a no-op on it BY CONSTRUCTION. Asserted
        // here rather than assumed, at 1e-6 -- tight enough that a wrong exponent split (k
        // instead of k-1, say) cannot hide inside it.
        const float Atm = S->GetSolarAtmosphericFactor();
        TestEqual(FString::Printf(
            TEXT("[elev %.0f] flat identity: m*sin^(k-1) reproduces the old sin^k"), ElevDeg),
            SinElev * Atm, FMath::Pow(SinElev, K), 1.e-6f);
        TestEqual(FString::Printf(
            TEXT("[elev %.0f] ...and GetSolarElevationFactor still reports sin^k unchanged"), ElevDeg),
            S->GetSolarElevationFactor(), FMath::Pow(SinElev, K), 1.e-6f);

        // ---- 1. BALL vs SHEET, as two MEMBERS OF ONE TYPE (ADR-0027 2b) -----------------
        // ONE type, one material (alpha), one sun -- only the geometry differs, and that is the
        // case the class mean could not represent: it handed both the area-weighted average.
        // SEPARATED, not co-located: two bodies at the origin occlude each other's sun trace. It
        // does not change a LEVEL's share (a key has no per-key trace, SunVis is 1 by contract
        // section 3), but the component test below reads real visibility and the rig must mean the
        // same thing in both.
        AStaticMeshActor* Sphere = SpawnMesh(Inner.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                             FVector(1.0f), FVector(0.0f, 0.0f, 0.0f));
        AStaticMeshActor* Plane  = SpawnMesh(Inner.World, TEXT("/Engine/BasicShapes/Plane.Plane"),
                                             FVector(1.0f), FVector(100000.0f, 0.0f, 0.0f));
        if (!Sphere || !Plane) { AddError(TEXT("could not spawn the sphere/plane rig")); return false; }

        const FThermalLevelKey PooledKey = MakePooledTypeLevel(*S, TEXT("ShapeTest_Stone"), 0.8f);
        const FThermalLevelKey BallKey   = MakeMemberTypeLevel(*S, PooledKey, Sphere, 0.8f);
        const FThermalLevelKey SheetKey  = MakeMemberTypeLevel(*S, PooledKey, Plane,  0.8f);

        TestTrue(TEXT("the two member keys are DISTINCT keys of the same type"),
                 !(BallKey == SheetKey) && BallKey.Name == PooledKey.Name
                 && SheetKey.Name == PooledKey.Name);
        TestFalse(TEXT("...and neither is the pooled key"),
                  BallKey == PooledKey || SheetKey == PooledKey);

        bool  bBallMeas = false, bSheetMeas = false;
        const float BallM  = S->ComputeLevelSolarShapeFactor(BallKey,  &bBallMeas);
        const float SheetM = S->ComputeLevelSolarShapeFactor(SheetKey, &bSheetMeas);

        TestTrue(FString::Printf(TEXT("[elev %.0f] the ball member's m is MEASURED, not a fallback"),
                                 ElevDeg), bBallMeas);
        TestTrue(FString::Printf(TEXT("[elev %.0f] the sheet member's m is MEASURED, not a fallback"),
                                 ElevDeg), bSheetMeas);

        // A sphere's projected/total area ratio is pi*r^2 / 4*pi*r^2 = 1/4 EXACTLY, for any sun.
        // Tolerance 0.01, not 1e-3: the UV tessellation plus the per-bin Jensen bias (saturate
        // applied after averaging a bin's directions biases a curved mesh DOWN) -- the same
        // tolerance and the same reasons as ThermalMeshPatternMeanTests' sphere case.
        TestEqual(FString::Printf(TEXT("[elev %.0f] the ball member's m is the isotropic 1/4"), ElevDeg),
                  BallM, 0.25f, 0.01f);
        // A single-sided plane has only up-facing triangles, so its mean is exactly sin(elev).
        TestEqual(FString::Printf(TEXT("[elev %.0f] the sheet member's m is sin(elev)"), ElevDeg),
                  SheetM, SinElev, 1.e-3f);

        // ---- 2. THE POOLED KEY IS FLAT, with two measurable members of that type present -----
        // Not "no members, so flat": the two actors above ARE of this type. The pooled key is
        // simply not a reduction over anything any more -- it is the level of the members that
        // could not be measured, and it says bShapeMeasured=false so a reader can tell.
        {
            bool bPooledMeas = true;
            const float PooledM = S->ComputeLevelSolarShapeFactor(PooledKey, &bPooledMeas);
            TestEqual(FString::Printf(
                TEXT("[elev %.0f] the POOLED type key keeps the flat sheet's sin(elev) even though "
                     "two measurable actors of that type exist (ADR-0027 2b)"), ElevDeg),
                PooledM, SinElev, 1.e-3f);
            TestFalse(TEXT("...and reports bShapeMeasured=FALSE, so the flat fallback is "
                           "distinguishable from a genuinely flat measurement"), bPooledMeas);
        }

        // THE relationship the ADR is about, asserted on the resolver's own output rather than on
        // m: DeltaSolar_C is what actually reaches the equilibrium.
        const FThermalLevel* BallLevel  = S->GetLevel(BallKey);
        const FThermalLevel* SheetLevel = S->GetLevel(SheetKey);
        if (!BallLevel || !SheetLevel) { AddError(TEXT("member levels missing")); return false; }

        FThermalInputsProvenance BallProv, SheetProv;
        const FThermalEqInputs BallIn  = S->ResolveLevelInputs(BallKey,  *BallLevel,  &BallProv);
        const FThermalEqInputs SheetIn = S->ResolveLevelInputs(SheetKey, *SheetLevel, &SheetProv);

        TestTrue(FString::Printf(
            TEXT("[elev %.0f] a ball and a sheet OF THE SAME TYPE do NOT read the same solar share "
                 "(they did until ADR-0027 2b: %.4f vs %.4f)"),
            ElevDeg, BallIn.DeltaSolarC, SheetIn.DeltaSolarC),
            !FMath::IsNearlyEqual(BallIn.DeltaSolarC, SheetIn.DeltaSolarC, 1.e-3f));

        // ...and the ratio is the GEOMETRIC one, 0.25 : sin(elev). 1% -- the sphere's own
        // tessellation tolerance, nothing looser.
        TestEqual(FString::Printf(
            TEXT("[elev %.0f] the ball:sheet solar-share ratio is the geometric 0.25/sin(elev)"),
            ElevDeg),
            BallIn.DeltaSolarC / SheetIn.DeltaSolarC, 0.25f / SinElev, 0.01f);

        // The sheet is the flat case, so its share must equal the PRE-ADR-0027 number exactly.
        // This is the "nothing flat moved" claim, made against the old formula, not against a
        // recorded value.
        const FThermalEnvironment Env = S->GetEnvironmentAt(FVector::ZeroVector);
        TestEqual(FString::Printf(
            TEXT("[elev %.0f] the SHEET member's share is bit-for-bit the old gain*alpha*sin^k"), ElevDeg),
            SheetIn.DeltaSolarC,
            Env.SolarBulkGain_C * 0.8f * FMath::Pow(SinElev, K), 1.e-3f);

        // Provenance reproduces the product a reader is told it can reproduce.
        TestEqual(FString::Printf(TEXT("[elev %.0f] provenance reproduces delta_solar_c"), ElevDeg),
                  BallProv.SolarBulkGain_C * BallProv.SolarAbsorptivity * BallProv.SunVisibility
                      * BallProv.SolarShapeFactor * Atm,
                  BallIn.DeltaSolarC, 1.e-3f);

        // ---- 4. the AMBIENT key is flat BY DESIGN -----------------------------------------
        // MakeAmbientKey() is the Class scope at ClassId 0. Fenced so the exemption stays
        // deliberate: a later change that "fixes" the ambient key by minting members for it fails
        // here and has to read the DEBT first -- on M1 its members are the whole scene.
        {
            FThermalLevelKey Ambient;
            Ambient.Scope   = EThermalLevelScope::Class;
            Ambient.ClassId = 0;
            Ambient.Actor   = RS::Thermal::MakeActorKeyName(Sphere);   // even WITH an actor

            bool bMeas = true;
            const float M = S->ComputeLevelSolarShapeFactor(Ambient, &bMeas);
            TestEqual(TEXT("the AMBIENT key stays flat even spelled as a member key (ADR-0027 "
                           "decision 2: its real membership is every untagged mesh in the world; "
                           "see the DEBT before changing this)"), M, SinElev, 1.e-3f);
            TestFalse(TEXT("...and says it is not a measurement"), bMeas);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// 2 -- MINTING: who gets a member level, who does not, and what the member MID renders about
// ---------------------------------------------------------------------------------------------
// RED (mechanism disabled, 2026-09-14): with EnsureMemberMID returning nullptr before it mints,
// no member key exists at all -- "the sphere owns a member level" and "the plane owns a member
// level" both fail, and with them every assertion that reads one. With the mint restored but the
// member branch of ComputeLevelSolarShapeFactor forced flat, the two levels exist but their m is
// sin(elev) = 1 for both and the member MID's PatternMean (0.25 for the sphere) no longer equals
// its level's m -- which is the invariant ADR-0026 section 2 is about.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeMemberLevelsTest,
    "RealisticSensors.Thermal.SolarShape.MemberLevels",
    TestFlags)
bool FRSThermalSolarShapeMemberLevelsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    // Overhead: the sheet's m is exactly 1 and the sphere's 0.25, so the two are maximally far
    // apart and a member level that fell back to flat is unmistakable.
    SpawnSun(Fx.World, 90.0f);
    const FVector SunDirToward(0.0, 0.0, 1.0);

    AStaticMeshActor* Sphere = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                         FVector(1.0f), FVector(0.0f, 0.0f, 0.0f));
    AStaticMeshActor* Plane  = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Plane.Plane"),
                                         FVector(1.0f), FVector(100000.0f, 0.0f, 0.0f));
    if (!Sphere || !Plane) { AddError(TEXT("could not spawn the sphere/plane rig")); return false; }

    // A SKELETAL actor of the same type: it cannot be measured, and gets its own member level all the
    // same, as a ball (ADR-0027 2b, amended 2026-12-24). Beside the sphere, so the two share one air.
    AActor* Skeletal = Fx.World->SpawnActor<AActor>();
    if (!Skeletal) { AddError(TEXT("could not spawn the skeletal subject")); return false; }
    {
        USkeletalMeshComponent* SKC = NewObject<USkeletalMeshComponent>(Skeletal);
        Skeletal->AddInstanceComponent(SKC);
        SKC->RegisterComponent();
    }

    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial (M_ThermalPass did not load) -- "
                      "no MID can be minted, so this test would prove nothing."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    // The POOLED key + MID the members are of. An inline override is a per-material-VALUE Type key
    // (ADR-0022) and needs no library asset, so it stands in for a library type here; the mint
    // path cannot tell the two apart.
    const FMaterialThermal Mat = MakeMat(0.8f);
    UMaterialInstanceDynamic* PooledMID = Sensor->GetOrCreateInlineMID(Mat);
    if (!PooledMID) { AddError(TEXT("GetOrCreateInlineMID minted nothing")); return false; }

    FThermalPooledSlot Pooled;
    Pooled.Key     = RS::Thermal::MakeInlineKey(Mat.LevelHash());
    Pooled.Mat     = Mat;
    Pooled.bPooled = true;

    UMaterialInstanceDynamic* SphereMID =
        Sensor->EnsureMemberMID(Pooled, Sphere, PooledMID, SunDirToward, /*bActorBound=*/false);
    UMaterialInstanceDynamic* PlaneMID =
        Sensor->EnsureMemberMID(Pooled, Plane, PooledMID, SunDirToward, /*bActorBound=*/false);
    UMaterialInstanceDynamic* SkeletalMID =
        Sensor->EnsureMemberMID(Pooled, Skeletal, PooledMID, SunDirToward, /*bActorBound=*/false);

    // (a) one member level per actor.
    TestTrue(TEXT("the sphere is minted its own member MID"), SphereMID != nullptr);
    TestTrue(TEXT("the plane is minted its own member MID"),  PlaneMID  != nullptr);
    TestTrue(TEXT("...and they are DIFFERENT MIDs, not one shared instance"),
             SphereMID != PlaneMID && SphereMID != PooledMID);

    TestTrue(TEXT("a SKELETAL actor of the same type is minted its own member MID too"),
             SkeletalMID != nullptr && SkeletalMID != PooledMID && SkeletalMID != SphereMID);

    const FThermalLevelKey SphereKey = RS::Thermal::MakeMemberKey(Pooled.Key, Sphere);
    const FThermalLevelKey PlaneKey  = RS::Thermal::MakeMemberKey(Pooled.Key, Plane);
    const FThermalLevel* SphereLevel = Subsys->GetLevel(SphereKey);
    const FThermalLevel* PlaneLevel  = Subsys->GetLevel(PlaneKey);
    if (!SphereLevel || !PlaneLevel)
    {
        AddError(TEXT("a mint did not register its member level"));
        return false;
    }
    TestTrue(TEXT("a member level is SEEDED at mint, not left at the 25 C struct default"),
             SphereLevel->LastThermalSeconds >= 0.0 && PlaneLevel->LastThermalSeconds >= 0.0);
    TestTrue(TEXT("the member level carries the TYPE's material bundle"),
             FMath::IsNearlyEqual(SphereLevel->Mat.SolarAbsorptivity, Mat.SolarAbsorptivity, 1.e-6f));
    TestTrue(TEXT("...probed AT THE ACTOR, not at the sensor"),
             SphereLevel->bHasProbe
             && SphereLevel->EnvProbeLocation.Equals(Sphere->GetActorLocation(), 1.0));

    // (a, continued) the two member levels differ by the geometric ratio -- the S14 case, in the
    // engine rather than in the registry: a sphere and a plane of ONE type, minted by the real
    // mint, reading different solar shares.
    bool bSphereMeas = false, bPlaneMeas = false;
    const float SphereM = Subsys->ComputeLevelSolarShapeFactor(SphereKey, &bSphereMeas);
    const float PlaneM  = Subsys->ComputeLevelSolarShapeFactor(PlaneKey,  &bPlaneMeas);
    TestTrue(TEXT("both minted member levels are MEASURED"), bSphereMeas && bPlaneMeas);
    TestEqual(TEXT("the sphere's member level takes the isotropic 1/4"), SphereM, 0.25f, 0.01f);
    TestEqual(TEXT("the plane's member level takes sin(elev) = 1 overhead"), PlaneM, 1.0f, 1.e-3f);

    // (b) the member that cannot be measured is solved as a ball: the sphere's temperature, not the pooled
    // (flat) level's, which is the hottest a level of this material can be under an overhead sun.
    {
        const FThermalLevel* SkeletalLevel = Subsys->GetLevel(RS::Thermal::MakeMemberKey(Pooled.Key, Skeletal));
        const FThermalLevel* PooledLevel   = Subsys->GetLevel(Pooled.Key);
        if (!SkeletalLevel || !PooledLevel) { AddError(TEXT("no skeletal member level, or no pooled one")); return false; }
        TestEqual(FString::Printf(TEXT("the skeletal member settles where the sphere does (%.3f, sphere %.3f, pooled %.3f C)"),
                                  SkeletalLevel->T_C, SphereLevel->T_C, PooledLevel->T_C),
                  SkeletalLevel->T_C, SphereLevel->T_C, 0.2f);
        TestTrue(TEXT("...and well below the pooled level, a flat sheet's in the same sun"),
                 SkeletalLevel->T_C < PooledLevel->T_C - 2.0f);
    }

    // (c) THE INVARIANT (ADR-0026 section 2): the member MID's pattern is zero-mean about the
    // member LEVEL, which means its PatternMean must be the number the level was solved with.
    // Asserted against the resolver, never against the literal 0.25 -- a hard-coded expectation
    // would pass even if the two halves were computed from different geometry.
    TestEqual(TEXT("the sphere's member MID renders its pattern about its OWN level's m"),
              SphereMID->K2_GetScalarParameterValue(TEXT("PatternMean")), SphereM, 1.e-4f);
    TestEqual(TEXT("the plane's member MID renders its pattern about its OWN level's m"),
              PlaneMID->K2_GetScalarParameterValue(TEXT("PatternMean")), PlaneM, 1.e-4f);
    TestTrue(TEXT("...and the two are genuinely different numbers, so the assertion has a gap "
                  "to fail through"),
             !FMath::IsNearlyEqual(SphereM, PlaneM, 0.1f));
    // The POOLED MID subtracts its pooled level's m, the flat sheet's (ADR-0027 2b as amended
    // 2026-12-21): 1 overhead, where it used to keep the isotropic 0.25.
    TestEqual(TEXT("the POOLED MID renders its pattern about its pooled level's m (the flat sheet's)"),
              PooledMID->K2_GetScalarParameterValue(TEXT("PatternMean")),
              Subsys->ComputeLevelSolarShapeFactor(Pooled.Key), 1.e-6f);
    TestEqual(TEXT("...which overhead is 1"), PooledMID->K2_GetScalarParameterValue(TEXT("PatternMean")), 1.0f, 1.e-3f);
    TestEqual(TEXT("a member MID is a clone of its pool: same emissivity, so a member cannot "
                   "silently render a different material from its type"),
              SphereMID->K2_GetScalarParameterValue(TEXT("Emissivity")),
              PooledMID->K2_GetScalarParameterValue(TEXT("Emissivity")), 1.e-6f);
    TestEqual(TEXT("...and the same MaterialTypeId, so the id mask still labels it as its type"),
              SphereMID->K2_GetScalarParameterValue(TEXT("MaterialTypeId")),
              PooledMID->K2_GetScalarParameterValue(TEXT("MaterialTypeId")), 1.e-6f);
    TestEqual(TEXT("the member MID renders its OWN level's temperature"),
              SphereMID->K2_GetScalarParameterValue(TEXT("BaseT_C")), SphereLevel->T_C, 1.e-3f);

    // (e) TWO ACTORS, ONE RS_Name: ADR-0024 says they are ONE addressable thing, so they share one
    // member key -- one level, one MID, one temperature. Documented rather than defended: it is an
    // authoring error of the copy-paste kind, and the failure mode is worth being able to read off
    // a get_levels dump.
    {
        AStaticMeshActor* TwinA = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                            FVector(1.0f), FVector(0.0f, 200000.0f, 0.0f));
        AStaticMeshActor* TwinB = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                            FVector(1.0f), FVector(0.0f, 400000.0f, 0.0f));
        if (!TwinA || !TwinB) { AddError(TEXT("could not spawn the RS_Name twins")); return false; }
        TwinA->Tags.Add(FName(TEXT("RS_Name:ShapeTest_Twin")));
        TwinB->Tags.Add(FName(TEXT("RS_Name:ShapeTest_Twin")));

        UMaterialInstanceDynamic* MidA =
            Sensor->EnsureMemberMID(Pooled, TwinA, PooledMID, SunDirToward, false);
        UMaterialInstanceDynamic* MidB =
            Sensor->EnsureMemberMID(Pooled, TwinB, PooledMID, SunDirToward, false);
        TestTrue(TEXT("two actors carrying the SAME RS_Name share ONE member key, hence one MID "
                      "and one level (ADR-0024's identity rule, stated at MakeActorKeyName)"),
                 MidA != nullptr && MidA == MidB);
        TestEqual(TEXT("...and that key is named by the TAG, not by either FName"),
                  RS::Thermal::MakeMemberKey(Pooled.Key, TwinA).Actor,
                  FName(TEXT("ShapeTest_Twin")));
    }

    // A BOUND actor is never minted a member: the bind path owns its temperature (H8b), and two
    // levels for one surface is the double temperature that removed. A FRESH actor, so what is
    // measured is the refusal and not a cache hit on an earlier mint.
    {
        AStaticMeshActor* Bound = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                            FVector(1.0f), FVector(0.0f, 600000.0f, 0.0f));
        if (!Bound) { AddError(TEXT("could not spawn the bound-actor subject")); return false; }
        TestTrue(TEXT("an actor the bind path owns is minted NO member MID"),
                 Sensor->EnsureMemberMID(Pooled, Bound, PooledMID, SunDirToward,
                                         /*bActorBound=*/true) == nullptr);
        TestTrue(TEXT("...and no member level competes with its ActorOverride one"),
                 Subsys->GetLevel(RS::Thermal::MakeMemberKey(Pooled.Key, Bound)) == nullptr);
    }

    // (f) THE WIRE: get_levels carries `actor`, non-empty on a member and empty on the pooled key.
    // Through the REAL handler -- a test that re-serialised the key itself would pass even if the
    // handler stopped emitting the field.
    if (USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>())
    {
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R =
            Api->InvokeMethod(TEXT("get_thermal_levels"), MakeShared<FJsonObject>(), Code, Msg);
        const TArray<TSharedPtr<FJsonValue>>* Levels = nullptr;
        if (R.IsValid() && R->TryGetArrayField(TEXT("levels"), Levels))
        {
            const FString WantActor = RS::Thermal::MakeActorKeyName(Sphere).ToString();
            const FString WantName  = Pooled.Key.Name.ToString();
            bool bSawMember = false, bSawPooled = false;
            for (const TSharedPtr<FJsonValue>& V : *Levels)
            {
                const TSharedPtr<FJsonObject> O = V->AsObject();
                if (!O.IsValid() || O->GetStringField(TEXT("name")) != WantName) { continue; }
                const FString ActorField = O->GetStringField(TEXT("actor"));
                if (ActorField == WantActor) { bSawMember = true; }
                if (ActorField.IsEmpty())    { bSawPooled = true; }
            }
            TestTrue(TEXT("get_levels reports the member level with its actor (ADR-0027 2b)"),
                     bSawMember);
            TestTrue(TEXT("...and the pooled level of the same type with an EMPTY actor, so the "
                          "two are distinguishable on the wire"), bSawPooled);
        }
        else
        {
            AddError(FString::Printf(TEXT("get_thermal_levels returned nothing (code %d: %s)"),
                                     Code, *Msg));
        }
    }
    else
    {
        AddError(TEXT("USensorApiSubsystem not present -- the get_levels wire half is UNRUN."));
    }

    return true;
}

// ---------------------------------------------------------------------------------------------
// 3 -- LIFETIME: a member level follows ActorOverride's rules
// ---------------------------------------------------------------------------------------------
// RED (mechanism disabled, 2026-09-14): with the mint removed there is no member MID to sweep and
// every assertion below fails at its first line ("the sphere is minted its own member MID").
// With the sweep present but ignoring the pin, the pinned member's level is removed and "a PIN
// outranks the sweep" goes red -- which is the case that loses a client's declared temperature.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeMemberLifetimeTest,
    "RealisticSensors.Thermal.SolarShape.MemberLifetime",
    TestFlags)
bool FRSThermalSolarShapeMemberLifetimeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    SpawnSun(Fx.World, 90.0f);
    const FVector SunDirToward(0.0, 0.0, 1.0);

    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial -- nothing can be minted."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    const FMaterialThermal Mat = MakeMat(0.8f);
    UMaterialInstanceDynamic* PooledMID = Sensor->GetOrCreateInlineMID(Mat);
    if (!PooledMID) { AddError(TEXT("GetOrCreateInlineMID minted nothing")); return false; }
    FThermalPooledSlot Pooled;
    Pooled.Key     = RS::Thermal::MakeInlineKey(Mat.LevelHash());
    Pooled.Mat     = Mat;
    Pooled.bPooled = true;

    auto Mint = [&](AActor* A) { return Sensor->EnsureMemberMID(Pooled, A, PooledMID, SunDirToward, false); };

    AStaticMeshActor* Loose  = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                         FVector(1.0f), FVector(0.0f, 0.0f, 0.0f));
    AStaticMeshActor* Held   = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                         FVector(1.0f), FVector(0.0f, 200000.0f, 0.0f));
    AStaticMeshActor* Doomed = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                         FVector(1.0f), FVector(0.0f, 400000.0f, 0.0f));
    if (!Loose || !Held || !Doomed) { AddError(TEXT("could not spawn the lifetime rig")); return false; }
    Held->Tags.Add(FName(TEXT("RS_Name:ShapeTest_Held")));

    TestTrue(TEXT("the sphere is minted its own member MID"),
             Mint(Loose) != nullptr && Mint(Held) != nullptr && Mint(Doomed) != nullptr);

    const FThermalLevelKey LooseKey  = RS::Thermal::MakeMemberKey(Pooled.Key, Loose);
    const FThermalLevelKey HeldKey   = RS::Thermal::MakeMemberKey(Pooled.Key, Held);
    const FThermalLevelKey DoomedKey = RS::Thermal::MakeMemberKey(Pooled.Key, Doomed);

    // PIN by name, over the REAL wire: scope + name + actor is how a client addresses a member.
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!Api)
    {
        AddError(TEXT("USensorApiSubsystem not present -- the pin-by-name half is UNRUN."));
        return false;
    }
    {
        int32 Code = 0; FString Msg;
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("scope"), TEXT("type"));
        P->SetStringField(TEXT("name"),  Pooled.Key.Name.ToString());
        P->SetStringField(TEXT("actor"), TEXT("ShapeTest_Held"));
        P->SetNumberField(TEXT("temp_c"), 88.0);
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("pin_thermal_level"), P, Code, Msg);
        TestTrue(FString::Printf(TEXT("a member level is pinnable by scope + name + actor "
                                      "(code %d: %s)"), Code, *Msg), R.IsValid());
        const FThermalLevel* L = Subsys->GetLevel(HeldKey);
        TestTrue(TEXT("...and the pin landed on the MEMBER key, not on the pooled one"),
                 L && L->bPinned && FMath::IsNearlyEqual(L->PinnedT_C, 88.0f, 1.e-3f));
        const FThermalLevel* PooledLevel = Subsys->GetLevel(Pooled.Key);
        TestTrue(TEXT("...leaving the pooled key of the same type unpinned"),
                 PooledLevel && !PooledLevel->bPinned);
    }

    // `actor` is refused on a scope that cannot carry one -- silently dropping it would answer for
    // a DIFFERENT level than the caller typed.
    {
        int32 Code = 0; FString Msg;
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("scope"), TEXT("actor_override"));
        P->SetStringField(TEXT("name"),  TEXT("Whatever"));
        P->SetStringField(TEXT("actor"), TEXT("Whatever"));
        P->SetNumberField(TEXT("temp_c"), 10.0);
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("pin_thermal_level"), P, Code, Msg);
        TestFalse(TEXT("'actor' on an actor_override pin is REFUSED, not ignored"), R.IsValid());
        TestEqual(TEXT("...as invalid params (-32602)"), Code, -32602);
    }

    // A COMPLETE walk that saw all three: nothing goes. (The sweep clears the marks it was given,
    // so the NEXT sweep is the one that speaks about a member nobody resolved.)
    TestEqual(TEXT("a sweep right after a walk that saw every member removes nothing"),
              Sensor->SweepMemberMIDs(/*bAfterFullWalk=*/true), 0);
    TestTrue(TEXT("...and every member level is still there"),
             Subsys->GetLevel(LooseKey) && Subsys->GetLevel(HeldKey) && Subsys->GetLevel(DoomedKey));

    // The actor goes. The GONE half of the sweep is the one a rescan performs (it walks no meshes,
    // so it cannot speak about "stopped resolving"). Driven through the REAL entry point,
    // `Rescan()`, and not by calling the sweep: a rescan is what the RPC and the streaming path
    // actually invoke, and it is the wiring — ReleaseOrphanedActorMIDBindings calling
    // SweepMemberMIDs(false) — that a direct call would leave unproven (mind: a green check is a
    // claim about the check). Rescan also reconciles every actor's binding, which must not disturb
    // the two survivors: they carry no thermal tag and no component, so nothing binds them.
    Doomed->Destroy();
    Sensor->Rescan();
    TestTrue(TEXT("a rescan removes the level of the member whose actor is gone"),
             Subsys->GetLevel(DoomedKey) == nullptr);
    TestTrue(TEXT("...while leaving the two live members alone"),
             Subsys->GetLevel(LooseKey) != nullptr && Subsys->GetLevel(HeldKey) != nullptr);

    // A COMPLETE walk that saw NEITHER survivor: both stopped resolving to that type. The unpinned
    // one's level goes; the pinned one's does NOT -- a pin is declared state and outranks a sweep.
    TestEqual(TEXT("a complete walk that resolved neither member drops both MIDs"),
              Sensor->SweepMemberMIDs(/*bAfterFullWalk=*/true), 2);
    TestTrue(TEXT("the UNPINNED member's level is removed when its actor stops resolving to "
                  "that class/type"),
             Subsys->GetLevel(LooseKey) == nullptr);
    {
        const FThermalLevel* L = Subsys->GetLevel(HeldKey);
        TestTrue(TEXT("a PINNED member level is NEVER removed by the sweep -- the pin outranks it"),
                 L != nullptr && L->bPinned
                 && FMath::IsNearlyEqual(L->PinnedT_C, 88.0f, 1.e-3f));
    }

    // Re-minting after a sweep is legal and finds the pin still standing: that is what makes a pin
    // ahead of (or across) a capture meaningful.
    TestTrue(TEXT("the member can be minted again"), Mint(Held) != nullptr);
    {
        const FThermalLevel* L = Subsys->GetLevel(HeldKey);
        TestTrue(TEXT("...and its pin survived the round trip"), L && L->bPinned);
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// 3b -- UPKEEP: what keeps a member level CORRECT between two captures
// ---------------------------------------------------------------------------------------------
// The mint is once; everything below happens on the walks after it, and each case here was a way
// for a member to go on rendering from a level that was gone, stale, or double-counted.
//
// RED — ONE probe build with all four mechanisms neutralised together, 2026-09-20,
// `Automation2bFixes_RED2_tagbound.log` in the thermal host project's evidence folder (41 pass / 2 fail). Each case
// below failed at its own assertion in that run, which is what ties a case to its mechanism;
// they were not neutralised one at a time:
//   (i)   with the Existing branch's re-register removed: "a re-minted member level exists again"
//         red -- the MID kept rendering from a key with no level (ResolveLevelT_C falls back to
//         air, so the actor silently renders ambient).
//   (ii)  with the probe re-stamp removed: "a moved member's probe follows it" red at the spawn
//         location.
//   (iii) with RemoveMemberLevelsForActor removed from the bind path: "binding an actor drops its
//         member level" red -- two levels for one surface, the double temperature H8b removed.
//   (iv)  with the hidden check removed from the sweep: "a HIDDEN member keeps its level" red --
//         a hide, which says nothing about temperature, threw away the level's whole history.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeMemberUpkeepTest,
    "RealisticSensors.Thermal.SolarShape.MemberUpkeep",
    TestFlags)
bool FRSThermalSolarShapeMemberUpkeepTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    SpawnSun(Fx.World, 90.0f);
    const FVector SunDirToward(0.0, 0.0, 1.0);

    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial -- nothing can be minted."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    const FMaterialThermal Mat = MakeMat(0.8f);
    UMaterialInstanceDynamic* PooledMID = Sensor->GetOrCreateInlineMID(Mat);
    if (!PooledMID) { AddError(TEXT("GetOrCreateInlineMID minted nothing")); return false; }
    FThermalPooledSlot Pooled;
    Pooled.Key     = RS::Thermal::MakeInlineKey(Mat.LevelHash());
    Pooled.Mat     = Mat;
    Pooled.bPooled = true;

    auto Mint = [&](AActor* A) { return Sensor->EnsureMemberMID(Pooled, A, PooledMID, SunDirToward, false); };
    auto Key  = [&](AActor* A) { return RS::Thermal::MakeMemberKey(Pooled.Key, A); };

    // --- (i) the LEVEL can go while the MID lives ------------------------------------------
    // Another material-mode sensor's post-walk sweep removes the level out of the world registry;
    // this sensor's MemberMIDs entry knows nothing about it. Simulated by removing the level
    // directly, which is exactly what that sweep does.
    AStaticMeshActor* Mover = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                        FVector(1.0f), FVector::ZeroVector);
    if (!Mover) { AddError(TEXT("could not spawn the upkeep rig")); return false; }
    if (!Mint(Mover)) { AddError(TEXT("the member was not minted at all")); return false; }

    TestTrue(TEXT("i: the swept-away level really is gone first"),
             Subsys->RemoveLevel(Key(Mover)) && Subsys->GetLevel(Key(Mover)) == nullptr);
    Mint(Mover);
    {
        const FThermalLevel* L = Subsys->GetLevel(Key(Mover));
        TestTrue(TEXT("i: a re-minted member level exists again"), L != nullptr);
        // SEEDED, not left at FThermalLevel's 25 C struct default: the cold-start sentinel is a
        // negative LastThermalSeconds, so a level that never advanced still carries it.
        TestTrue(TEXT("i: ...and it was cold-started, not left at the 25 C struct default"),
                 L != nullptr && L->LastThermalSeconds >= 0.0);
        TestTrue(TEXT("i: ...with the member's own probe, at the actor"),
                 L != nullptr && L->bHasProbe
                 && L->EnvProbeLocation.Equals(Mover->GetActorLocation(), 1.0));
    }

    // --- (ii) the PROBE follows a moving member, and its history does not reset -------------
    Subsys->PinLevel(Key(Mover), 77.0f);
    Mover->SetActorLocation(FVector(0.0, 0.0, 10.0));          // 10 cm: under the threshold
    Mint(Mover);
    TestTrue(TEXT("ii: a move under the threshold does NOT re-stamp the probe"),
             Subsys->GetLevel(Key(Mover))->EnvProbeLocation.Equals(FVector::ZeroVector, 1.0));

    Mover->SetActorLocation(FVector(500.0, 0.0, 0.0));          // 5 m: over it
    Mint(Mover);
    {
        const FThermalLevel* L = Subsys->GetLevel(Key(Mover));
        TestTrue(TEXT("ii: a moved member's probe follows it"),
                 L != nullptr && L->EnvProbeLocation.Equals(FVector(500.0, 0.0, 0.0), 1.0));
        TestTrue(TEXT("ii: ...and the re-stamp keeps the level's pin and its held value"),
                 L != nullptr && L->bPinned && FMath::IsNearlyEqual(L->PinnedT_C, 77.0f, 1.e-3f));
    }

    // --- (iii) BINDING an actor takes its member level away (unless pinned) -----------------
    // The bind path wins: from the next walk on, no member MID is minted for a bound actor, so a
    // member level left behind is a second temperature for one surface that nothing would render.
    AStaticMeshActor* Bound       = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                              FVector(1.0f), FVector(0.0, 200000.0, 0.0));
    AStaticMeshActor* BoundPinned = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                              FVector(1.0f), FVector(0.0, 400000.0, 0.0));
    if (!Bound || !BoundPinned) { AddError(TEXT("could not spawn the bind rig")); return false; }
    Mint(Bound);
    Mint(BoundPinned);
    Subsys->PinLevel(Key(BoundPinned), 66.0f);
    TestTrue(TEXT("iii: both members have levels before the bind"),
             Subsys->GetLevel(Key(Bound)) && Subsys->GetLevel(Key(BoundPinned)));

    for (AStaticMeshActor* A : { Bound, BoundPinned })
    {
        UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(A);
        C->Temperature_C = 40.0f;
        A->AddInstanceComponent(C);
        C->RegisterComponent();
        Sensor->ReconcileActorMIDBinding(A);   // the ONE legal way to bind (H9)
    }
    TestTrue(TEXT("iii: binding an actor drops its UNPINNED member level"),
             Subsys->GetLevel(Key(Bound)) == nullptr);
    {
        const FThermalLevel* L = Subsys->GetLevel(Key(BoundPinned));
        TestTrue(TEXT("iii: ...while a PINNED one survives it, as it survives the sweep"),
                 L != nullptr && L->bPinned && FMath::IsNearlyEqual(L->PinnedT_C, 66.0f, 1.e-3f));
    }

    // --- (iv) HIDDEN is not GONE --------------------------------------------------------------
    // The resolve walk skips invisible meshes, so a hidden member is never marked seen. Without the
    // hidden check it reads as "stopped resolving" and loses everything it had integrated.
    AStaticMeshActor* Hidden  = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                          FVector(1.0f), FVector(0.0, 600000.0, 0.0));
    AStaticMeshActor* Visible = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                          FVector(1.0f), FVector(0.0, 800000.0, 0.0));
    if (!Hidden || !Visible) { AddError(TEXT("could not spawn the visibility rig")); return false; }
    Mint(Hidden);
    Mint(Visible);
    Hidden->GetStaticMeshComponent()->SetVisibility(false);
    TestFalse(TEXT("iv: the hidden member's mesh reads as invisible (the resolve walk's own test)"),
              Hidden->GetStaticMeshComponent()->IsVisible());

    // TWO complete walks: the first only CLEARS the marks the mints left, so the second is the one
    // that speaks about a member nobody resolved. Neither actor is walked here (there is no
    // capture in a NullRHI world), so both look "stopped" to the sweep — and only the visible one
    // should go.
    Sensor->SweepMemberMIDs(/*bAfterFullWalk=*/true);
    Sensor->SweepMemberMIDs(/*bAfterFullWalk=*/true);
    TestTrue(TEXT("iv: a HIDDEN member keeps its level across a complete walk that missed it"),
             Subsys->GetLevel(Key(Hidden)) != nullptr);
    TestTrue(TEXT("iv: ...and the VISIBLE one that stopped resolving does not (the control)"),
             Subsys->GetLevel(Key(Visible)) == nullptr);

    // Gone is still gone: hidden buys a member nothing once its actor is destroyed.
    const FThermalLevelKey HiddenKey = Key(Hidden);
    Hidden->Destroy();
    Sensor->SweepMemberMIDs(/*bAfterFullWalk=*/false);
    TestTrue(TEXT("iv: a DESTROYED member loses its level even though it was hidden"),
             Subsys->GetLevel(HiddenKey) == nullptr);

    // --- (v) a PIN-CREATED member level is adopted, and COLD-STARTED --------------------------
    // The client's legal sequence: pin the member key ahead of the mint, then release it. That
    // leaves a level with a DEFAULT FMaterialThermal and NO PROBE — physics it never asked for —
    // which the first mint has to adopt. RegisterLevel arms its cold-start sentinel for the
    // material change, and if nobody fires it the level keeps the released pin's number for the
    // whole run: `Tick` advances levels only while the clock RUNS, and every stage pins its hour
    // at rate 0.
    //
    // AT THE ORIGIN, deliberately: the distance test cannot fire (the probe of a pin-created
    // level is ZeroVector), so `!bHasProbe` is the only thing that can trigger the register here.
    AStaticMeshActor* PinFirst = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                           FVector(1.0f), FVector::ZeroVector);
    if (!PinFirst) { AddError(TEXT("could not spawn the pin-first rig")); return false; }
    const FThermalLevelKey PinFirstKey = Key(PinFirst);
    Subsys->PinLevel(PinFirstKey, 55.0f);
    Subsys->ReleaseLevel(PinFirstKey);
    {
        const FThermalLevel* L = Subsys->GetLevel(PinFirstKey);
        TestTrue(TEXT("v: the pin-created level starts with no probe and a default material"),
                 L != nullptr && !L->bHasProbe
                 && !FMath::IsNearlyEqual(L->Mat.SolarAbsorptivity, 0.8f, 1.e-3f));
    }

    TestTrue(TEXT("v: the member mints over the pin-created level"), Mint(PinFirst) != nullptr);
    {
        const FThermalLevel* L = Subsys->GetLevel(PinFirstKey);
        TestTrue(TEXT("v: ...adopting the type's material and a probe at the actor"),
                 L != nullptr && L->bHasProbe
                 && FMath::IsNearlyEqual(L->Mat.SolarAbsorptivity, 0.8f, 1.e-3f));
        // THE one that goes red without the seed: the adoption arms the sentinel, and only an
        // explicit cold start clears it while the clock is frozen.
        TestTrue(TEXT("v: ...and was COLD-STARTED, not left holding the released pin's number"),
                 L != nullptr && L->LastThermalSeconds >= 0.0);
    }

    return true;
}

// ---------------------------------------------------------------------------------------------
// 3c -- a member key PINNED onto an unmeasurable actor is a legal client sequence
// ---------------------------------------------------------------------------------------------
// `pin_thermal_level` creates the level for any key whose actor the guard does not refuse, and an
// actor that cannot be measured -- no mesh at all here, a skeletal one in a real scene -- is not
// refused. So the whole sequence below is legal. ComputeLevelSolarShapeFactor once held it to be
// impossible with an `ensure`, which took down an automation case for something a client is entitled
// to do. Its level takes a ball's share, reported unmeasured; only a key whose actor is not there
// falls flat.
//
// RED with the ensure restored, 2026-09-20,
// `Automation2bFixes_RED3_ensure.log` in the thermal host project's evidence folder: this test fails on the
// get_thermal_inputs call, which is exactly the "unrelated automation case" an ensure costs.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeMemberPinUnmeasurableTest,
    "RealisticSensors.Thermal.SolarShape.MemberPinUnmeasurable",
    TestFlags)
bool FRSThermalSolarShapeMemberPinUnmeasurableTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!Api) { AddError(TEXT("USensorApiSubsystem not present.")); return false; }

    // A SUN is required for this to prove anything: with no directional source
    // ComputeLevelSolarShapeFactor returns before it ever looks at the actor, and the test would
    // pass without reaching the branch it is about.
    SpawnSun(Fx.World, 90.0f);

    // No mesh at all: unmeasurable, and not bound by anything, so the pin guard accepts it.
    AActor* Bare = Fx.World->SpawnActor<AActor>();
    if (!Bare) { AddError(TEXT("could not spawn the bare actor")); return false; }
    Bare->Tags.Add(FName(TEXT("RS_Name:ShapeTest_Unmeasurable")));

    const TCHAR* TypeName = TEXT("Stone");
    auto Call = [Api](const TCHAR* Method, const TSharedPtr<FJsonObject>& P,
                      int32& OutCode, FString& OutMsg)
    {
        return Api->InvokeMethod(Method, P, OutCode, OutMsg);
    };
    auto MemberParams = [TypeName]
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("scope"), TEXT("type"));
        P->SetStringField(TEXT("name"),  TypeName);
        P->SetStringField(TEXT("actor"), TEXT("ShapeTest_Unmeasurable"));
        return P;
    };

    {
        int32 Code = 0; FString Msg;
        TSharedPtr<FJsonObject> P = MemberParams();
        P->SetNumberField(TEXT("temp_c"), 42.0);
        TestTrue(FString::Printf(TEXT("the member pin on an unmeasurable actor is ACCEPTED "
                                      "(code %d: %s)"), Code, *Msg),
                 Call(TEXT("pin_thermal_level"), P, Code, Msg).IsValid());
    }

    // THE call that used to hit the ensure: resolving that key's inputs walks
    // ComputeLevelSolarShapeFactor, which finds the actor and fails to measure it. Twice: made, then
    // read from the cache.
    for (int32 Pass = 0; Pass < 2; ++Pass)
    {
        int32 Code = 0; FString Msg;
        const TSharedPtr<FJsonObject> R = Call(TEXT("get_thermal_inputs"), MemberParams(), Code, Msg);
        TestTrue(FString::Printf(TEXT("get_thermal_inputs answers for it, pass %d (code %d: %s)"),
                                 Pass, Code, *Msg), R.IsValid());
        if (!R.IsValid()) { continue; }
        const TArray<TSharedPtr<FJsonValue>>* Levels = nullptr;
        if (!R->TryGetArrayField(TEXT("levels"), Levels) || !Levels || Levels->Num() != 1)
        {
            AddError(TEXT("get_thermal_inputs did not return exactly one level for the member key."));
            continue;
        }
        const TSharedPtr<FJsonObject> Entry = (*Levels)[0]->AsObject();
        const TSharedPtr<FJsonObject>* Prov = nullptr;
        bool bMeasured = true;
        TestTrue(TEXT("...and says the shape was NOT measured, rather than claiming a shape"),
                 Entry.IsValid()
                 && Entry->TryGetObjectField(TEXT("provenance"), Prov) && Prov && Prov->IsValid()
                 && (*Prov)->TryGetBoolField(TEXT("shape_measured"), bMeasured)
                 && !bMeasured);
        double ShapeFactor = -1.0;
        if (Prov && Prov->IsValid()) { (*Prov)->TryGetNumberField(TEXT("solar_shape_factor"), ShapeFactor); }
        TestEqual(TEXT("...and that it is a ball's 0.25, not the flat sheet's sin(elev) = 1"),
                  ShapeFactor, (double)RS::Thermal::IsotropicPatternMean, 1.e-6);
    }

    // A key whose actor is NOT THERE (pinned ahead of its spawn, streamed out) has no body to be a ball: flat.
    {
        FThermalLevelKey Absent;
        Absent.Scope = EThermalLevelScope::Type;
        Absent.Name  = FName(TypeName);
        Absent.Actor = FName(TEXT("ShapeTest_NobodyHere"));
        bool bMeasured = true;
        TestEqual(TEXT("a member key whose actor is not found keeps the flat sheet's share"),
                  Subsys->ComputeLevelSolarShapeFactor(Absent, &bMeasured), 1.0f, 1.e-3f);
        TestFalse(TEXT("...reported unmeasured"), bMeasured);
    }

    {
        int32 Code = 0; FString Msg;
        TestTrue(TEXT("and the level releases cleanly"),
                 Call(TEXT("release_thermal_level"), MemberParams(), Code, Msg).IsValid());
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// 3d -- a member that cannot be measured is a BALL, in its level and in its pattern (ADR-0027 2b,
//       amended 2026-12-24)
// ---------------------------------------------------------------------------------------------
// The rule at several sun heights, one below 14.5 degrees (where the flat sheet's share is under 0.25 and the
// two rules err the other way): the member set of a skeletal actor subtracts bit for bit the share its level is
// solved with, 0.25 and reported unmeasured, while the pooled set and level of the SAME type keep the flat
// sheet's, and a measured member beside it keeps what its own geometry gives.
// Then an actor whose measurability CHANGES while its key lives: the level's share follows the pattern's at the
// next push, though the sun (the level cache's only signature) stood still.
// RED (2026-12-24, the flat fall back put back and NoteActorMeasurability made to do nothing): the level read
// sin(elev) against a pushed 0.25 at every height, and the turned plane's level kept its old share.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeMemberUnmeasurableTest,
    "RealisticSensors.Thermal.SolarShape.MemberUnmeasurable",
    TestFlags)
bool FRSThermalSolarShapeMemberUnmeasurableTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }
    UThermalObjectComponent* Sun = SpawnSun(Fx.World, 60.0f);

    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial -- no MID can be minted."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    const FMaterialThermal Mat = MakeMat(0.8f);
    UMaterialInstanceDynamic* PooledMID = Sensor->GetOrCreateInlineMID(Mat);
    if (!PooledMID) { AddError(TEXT("GetOrCreateInlineMID minted nothing")); return false; }
    FThermalPooledSlot Pooled;
    Pooled.Key     = RS::Thermal::MakeInlineKey(Mat.LevelHash());
    Pooled.Mat     = Mat;
    Pooled.bPooled = true;

    auto AddSkeletal = [](AActor* A)
    {
        USkeletalMeshComponent* SKC = NewObject<USkeletalMeshComponent>(A);
        A->AddInstanceComponent(SKC);
        SKC->RegisterComponent();
        return SKC;
    };
    AActor* Body = Fx.World->SpawnActor<AActor>();
    AStaticMeshActor* Plane = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Plane.Plane"), FVector(1.0f),
                                        FVector(100000.0f, 0.0f, 0.0f));
    if (!Body || !Plane) { AddError(TEXT("could not spawn the rig")); return false; }
    AddSkeletal(Body);

    const FVector Toward60 = Sun->GetEffectiveDirectionOrPosition().GetSafeNormal();
    UMaterialInstanceDynamic* BodyMID  = Sensor->EnsureMemberMID(Pooled, Body,  PooledMID, Toward60, false);
    UMaterialInstanceDynamic* PlaneMID = Sensor->EnsureMemberMID(Pooled, Plane, PooledMID, Toward60, false);
    if (!TestTrue(TEXT("both actors own a member set"), BodyMID && PlaneMID)) { return false; }
    const FThermalLevelKey BodyKey  = RS::Thermal::MakeMemberKey(Pooled.Key, Body);
    const FThermalLevelKey PlaneKey = RS::Thermal::MakeMemberKey(Pooled.Key, Plane);
    auto Pushed = [](UMaterialInstanceDynamic* MID) { return MID->K2_GetScalarParameterValue(TEXT("PatternMean")); };

    for (const float Elev : { 5.0f, 30.0f, 60.0f, 90.0f })
    {
        Sun->SetWorldRotation(FRotator(-Elev, 0.0f, 0.0f));
        Sensor->PushPerActorEnvironmentToMIDs();
        const float SinElev = FMath::Sin(FMath::DegreesToRadians(Elev));
        bool bBodyMeas = true, bPlaneMeas = false, bPooledMeas = true;
        const float BodyM   = Subsys->ComputeLevelSolarShapeFactor(BodyKey, &bBodyMeas);
        const float PlaneM  = Subsys->ComputeLevelSolarShapeFactor(PlaneKey, &bPlaneMeas);
        const float PooledM = Subsys->ComputeLevelSolarShapeFactor(Pooled.Key, &bPooledMeas);
        const FString At = FString::Printf(TEXT("[elev %.0f]"), Elev);
        TestTrue(At + TEXT(" the skeletal member subtracts exactly the share its level is solved with"),
                 Pushed(BodyMID) == BodyM);
        TestTrue(At + TEXT(" ...a ball's 0.25"), BodyM == RS::Thermal::IsotropicPatternMean);
        TestFalse(At + TEXT(" ...reported unmeasured"), bBodyMeas);
        TestEqual(At + TEXT(" the pooled level of the same type keeps the flat sheet's share"), PooledM, SinElev, 1.e-3f);
        TestTrue(At + TEXT(" ...and its set still subtracts it"), Pushed(PooledMID) == PooledM);
        TestFalse(At + TEXT(" ...unmeasured"), bPooledMeas);
        TestTrue(At + TEXT(" the measured member beside it keeps its own"), bPlaneMeas && Pushed(PlaneMID) == PlaneM);
        TestEqual(At + TEXT(" ...a plane's sin(elev)"), PlaneM, SinElev, 1.e-3f);
    }

    // The sun now stands at 90 degrees and does not move again. The plane's mesh goes and a skeletal body comes.
    UStaticMeshComponent* SMC = Plane->GetStaticMeshComponent();
    UStaticMesh* PlaneMesh = SMC->GetStaticMesh();
    SMC->SetStaticMesh(nullptr);
    USkeletalMeshComponent* SKC = AddSkeletal(Plane);
    Sensor->PushPerActorEnvironmentToMIDs();
    {
        bool bMeasured = true;
        const float M = Subsys->ComputeLevelSolarShapeFactor(PlaneKey, &bMeasured);
        TestTrue(FString::Printf(TEXT("turned skeletal under a standing sun: the level's share follows the pattern's (%.4f, %.4f)"),
                                 M, Pushed(PlaneMID)),
                 M == Pushed(PlaneMID) && M == RS::Thermal::IsotropicPatternMean && !bMeasured);
    }
    // And back.
    SKC->DestroyComponent();
    SMC->SetStaticMesh(PlaneMesh);
    Sensor->PushPerActorEnvironmentToMIDs();
    {
        bool bMeasured = false;
        const float M = Subsys->ComputeLevelSolarShapeFactor(PlaneKey, &bMeasured);
        TestTrue(FString::Printf(TEXT("turned back: measured again, and the two agree (%.4f, %.4f)"), M, Pushed(PlaneMID)),
                 M == Pushed(PlaneMID) && bMeasured && FMath::IsNearlyEqual(M, 1.0f, 1.e-3f));
    }

    // Two actors may carry one RS_Name and so share one key: the one the key did not resolve to clears nothing.
    Subsys->ConsumePatternMeanCost();
    Subsys->NoteActorMeasurability(PlaneKey, *Body, /*bMeasured=*/false);
    Subsys->ComputeLevelSolarShapeFactor(PlaneKey);
    TestEqual(TEXT("another actor's measurability leaves the key's kept share alone (no new measurement)"),
              Subsys->ConsumePatternMeanCost().Calls, 0);

    // A member that cannot be measured keeps its share while it moves, and its probe follows it.
    AActor* Walker = Fx.World->SpawnActor<AActor>();
    if (!Walker) { AddError(TEXT("could not spawn the tagged body")); return false; }
    Walker->SetRootComponent(AddSkeletal(Walker));
    Walker->Tags.Add(FName(TEXT("RS_Name:ShapeTest_Walker")));
    const FThermalLevelKey WalkerKey = RS::Thermal::MakeMemberKey(Pooled.Key, Walker);
    Sensor->EnsureMemberMID(Pooled, Walker, PooledMID, FVector::UpVector, false);
    Subsys->ComputeLevelSolarShapeFactor(WalkerKey);
    Walker->SetActorLocation(FVector(0.0f, 5000.0f, 0.0f));
    Sensor->FollowBranchMembers();
    {
        bool bMeasured = true;
        const float M = Subsys->ComputeLevelSolarShapeFactor(WalkerKey, &bMeasured);
        const FThermalLevel* Level = Subsys->GetLevel(WalkerKey);
        TestTrue(TEXT("moved: a ball's 0.25 still, unmeasured"), M == RS::Thermal::IsotropicPatternMean && !bMeasured);
        TestTrue(TEXT("moved: the level's environment probe went along"),
                 Level && Level->EnvProbeLocation.Equals(Walker->GetActorLocation(), 1.0));
    }
    // Its RS_Name moves to an actor that can be measured: the kept share answered for the old actor and goes.
    // RED (2026-12-24, RegisterLevel's name check taken out): 0.25, unmeasured, was still the answer.
    AStaticMeshActor* Heir = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Plane.Plane"), FVector(1.0f),
                                       FVector(0.0f, 9000.0f, 0.0f));
    if (!Heir) { AddError(TEXT("could not spawn the heir")); return false; }
    Heir->Tags = Walker->Tags;
    Walker->Tags.Reset();
    Subsys->RegisterLevel(WalkerKey, Mat, Heir->GetActorLocation());
    {
        bool bMeasured = false;
        const float M = Subsys->ComputeLevelSolarShapeFactor(WalkerKey, &bMeasured);
        TestTrue(FString::Printf(TEXT("the name moved to a measurable actor: its own share answers (%.4f)"), M),
                 bMeasured && FMath::IsNearlyEqual(M, 1.0f, 1.e-3f));
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// 4 -- the COMPONENT path: an actor's own geometry shapes its solar share
// ---------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeComponentTest,
    "RealisticSensors.Thermal.SolarShape.Component",
    TestFlags)
bool FRSThermalSolarShapeComponentTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    SpawnSun(Fx.World, 90.0f);

    // Two actors, same material, same sun; a sphere and a plane, each with its own
    // UThermalObjectComponent -- the S09 boulder / S09 pond shapes exactly.
    // FAR APART, because a component's share carries a real traced SunVis: co-located at the
    // origin the plane's up-trace hits the sphere, its DeltaSolar_C is 0, and the ratio below is
    // an infinity that says nothing about shape. (Measured while proving this test red — the
    // inverted build reported ratio=inf, which is a RIG fault, not the mechanism's.)
    auto MakeBody = [&Fx](const TCHAR* MeshPath, const FVector& Loc) -> UThermalObjectComponent*
    {
        AStaticMeshActor* Actor = SpawnMesh(Fx.World, MeshPath, FVector(1.0f), Loc);
        if (!Actor) { return nullptr; }
        UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(Actor);
        C->Shape              = EThermalSourceShape::Sphere;
        C->SolarAbsorptivity  = 0.8f;
        C->Emissivity         = 0.95f;
        Actor->AddInstanceComponent(C);
        C->RegisterComponent();
        // On the COMPONENT, not inherited from the actor: an instance component registered
        // without an attach parent stays at the world origin however far the actor was spawned
        // (the same trap the sun rig's rotation comment names). Left unset,
        // BOTH bodies' components sat at the origin and the plane's sun trace hit the sphere —
        // SunVis 0, DeltaSolar_C 0, and a ball:sheet ratio of infinity that said nothing about
        // shape. MEASURED, not reasoned: that is what the first green run reported.
        C->SetWorldLocation(Loc);
        return C;
    };

    UThermalObjectComponent* Ball  = MakeBody(TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                              FVector(0.0f, 0.0f, 0.0f));
    UThermalObjectComponent* Sheet = MakeBody(TEXT("/Engine/BasicShapes/Plane.Plane"),
                                              FVector(100000.0f, 0.0f, 0.0f));
    if (!Ball || !Sheet) { AddError(TEXT("could not build the component rig")); return false; }

    const FThermalEnvironment Env = Subsys->GetEnvironmentAt(FVector::ZeroVector);
    FThermalInputsProvenance BallProv, SheetProv;
    const FThermalEqInputs BallIn  = Subsys->ResolveComponentInputs(Ball,  Env, &BallProv);
    const FThermalEqInputs SheetIn = Subsys->ResolveComponentInputs(Sheet, Env, &SheetProv);

    // The rig's own precondition: both bodies actually SEE the sun. Without this an occluded
    // rig would fail the ratio assertions below and read as a shape defect.
    TestEqual(TEXT("the ball component sees the sun (rig precondition)"),
              BallProv.SunVisibility, 1.0f, 1.e-3f);
    TestEqual(TEXT("the sheet component sees the sun (rig precondition)"),
              SheetProv.SunVisibility, 1.0f, 1.e-3f);

    TestTrue(TEXT("the ball component's shape is MEASURED from its own mesh"),
             BallProv.bShapeMeasured);
    TestTrue(TEXT("the sheet component's shape is MEASURED from its own mesh"),
             SheetProv.bShapeMeasured);
    TestEqual(TEXT("the ball component's m is the isotropic 1/4"),
              BallProv.SolarShapeFactor, 0.25f, 0.01f);
    TestEqual(TEXT("the sheet component's m is sin(elev) = 1 overhead"),
              SheetProv.SolarShapeFactor, 1.0f, 1.e-3f);

    TestTrue(FString::Printf(
        TEXT("a ball and a sheet COMPONENT of the same material in the same sun do not read the "
             "same solar share (%.4f vs %.4f)"), BallIn.DeltaSolarC, SheetIn.DeltaSolarC),
        !FMath::IsNearlyEqual(BallIn.DeltaSolarC, SheetIn.DeltaSolarC, 1.e-3f));
    TestEqual(TEXT("the component ball:sheet ratio is the geometric 0.25/sin(elev)"),
              BallIn.DeltaSolarC / SheetIn.DeltaSolarC, 0.25f, 0.01f);

    // An actor with NO measurable geometry takes the isotropic 0.25 and says so -- the S09 cars
    // (skeletal) land here, which is why their -22 C is a FALLBACK and not a measurement.
    {
        AActor* Bare = Fx.World->SpawnActor<AActor>();
        UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(Bare);
        C->Shape             = EThermalSourceShape::Sphere;
        C->SolarAbsorptivity = 0.8f;
        Bare->AddInstanceComponent(C);
        C->RegisterComponent();

        FThermalInputsProvenance Prov;
        Subsys->ResolveComponentInputs(C, Env, &Prov);
        TestEqual(TEXT("an unmeasurable body takes the isotropic 0.25, the same as its pattern"),
                  Prov.SolarShapeFactor, RS::Thermal::IsotropicPatternMean, 1.e-6f);
        TestFalse(TEXT("...and reports it as a FALLBACK, not a measurement"), Prov.bShapeMeasured);
    }

    return true;
}

// ---------------------------------------------------------------------------------------------
// 6 -- THE PATTERN'S GAIN IS THE ATMOSPHERIC HALF (M1 r2 finding F1, 2026-09-20)
// ---------------------------------------------------------------------------------------------
// ADR-0027 decision 1 split the level's solar rise into a SHAPE half `m` and an ATMOSPHERIC half
// `sin(elev)^(k-1)`. The pattern push predated that split and still multiplied by the whole
// `sin(elev)^k` -- but the shader's per-pixel `saturate(N.Sun)` IS the shape half, so sin(elev)
// was counted twice. The gain came out 1/sin(elev) too SMALL, so a shaded pixel rendered
// `alpha*gain*m*(1 - sin(elev))` ABOVE the no-sun equilibrium its own level implies -- S14
// measured that intercept at +0.851 C before the fix -- while the lit-to-shadow contrast came
// out correspondingly too faint (~2.7x at sin(elev) = 0.3). The landscape's missing alpha ran
// the other way, which is why M1 at 14:00 saw only 2.2 C of net error.
//
// THE ELEVATION MATTERS HERE. Every other test in this file runs at 90 deg where sin(elev) = 1
// and the two factors are numerically IDENTICAL -- the defect is invisible. 35 deg is off any
// round number and makes them 0.5437 vs 0.9466.
//
// RED: revert the one line at PushMemberMIDScalars (`* AtmFac` -> `* ThermalSubsys->
// GetSolarElevationFactor()`) and the pushed gain reads 0.574 of what it should, failing both
// assertions below -- the second by a whole degree of rendered temperature.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapePatternGainTest,
    "RealisticSensors.Thermal.SolarShape.PatternGain",
    TestFlags)
bool FRSThermalSolarShapePatternGainTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    // A CLIMATE PROFILE, because assertion (b) below is about ONE solar model and the bare
    // FThermalEnvironment fallback authors two: SolarBulkGain_C 20 against SolarSurfaceGain_C 15.
    // Every shipped profile sets the pair equal (UThermalClimateProfile's own defaults are 35/35;
    // the presets are 40/40, 20/20, 50/50, 50/50, 10/10), so this is the ordinary case and the
    // fixture default is the odd one. Asserted below rather than assumed.
    Subsys->DefaultClimateProfile = NewObject<UThermalClimateProfile>(Fx.World);

    constexpr float ElevDeg = 35.0f;
    SpawnSun(Fx.World, ElevDeg);
    const float SinElev = FMath::Sin(FMath::DegreesToRadians(ElevDeg));
    const float K       = FMath::Max(Subsys->SolarElevationExponent, 1.0f);
    const float Atm     = Subsys->GetSolarAtmosphericFactor();
    const float Elev    = Subsys->GetSolarElevationFactor();
    // The rig only means something if the two factors are far apart -- at 90 deg they are equal
    // and this whole test would pass against the defect.
    TestTrue(FString::Printf(TEXT("[elev %.0f] the two solar factors are far apart (atm %.4f vs "
                                  "elevation %.4f), so the assertions below have a gap to fail "
                                  "through"), ElevDeg, Atm, Elev),
             !FMath::IsNearlyEqual(Atm, Elev, 0.1f));
    TestEqual(TEXT("...and the atmospheric factor really is sin^(k-1)"),
              Atm, FMath::Pow(SinElev, K - 1.0f), 1.e-6f);

    // The sun is toward +X at 35 deg, so a sphere at the origin is unoccluded. A SPHERE because
    // its `m` (0.25) is maximally unlike sin(elev) (0.5736): if the push and the level ever used
    // one number for both halves, the shaded-end identity below could not hold.
    AStaticMeshActor* Sphere = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                         FVector(1.0f), FVector(0.0f, 0.0f, 0.0f));
    if (!Sphere) { AddError(TEXT("could not spawn the sphere")); return false; }

    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial (M_ThermalPass did not load) -- "
                      "no MID can be minted, so this test would prove nothing."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    const FMaterialThermal Mat = MakeMat(0.8f);
    UMaterialInstanceDynamic* PooledMID = Sensor->GetOrCreateInlineMID(Mat);
    if (!PooledMID) { AddError(TEXT("GetOrCreateInlineMID minted nothing")); return false; }

    FThermalPooledSlot Pooled;
    Pooled.Key     = RS::Thermal::MakeInlineKey(Mat.LevelHash());
    Pooled.Mat     = Mat;
    Pooled.bPooled = true;

    // FROM THE ENGINE, not rebuilt by hand. `SpawnSun` pitches the component by -ElevDeg and
    // RS reads toward-sun as -forward, which puts it on -X -- a hand-written
    // (cos(elev), 0, sin(elev)) has the X sign BACKWARDS. That error is invisible to a sphere
    // (its m is 0.25 either way) and silently put the occluder below on the wrong side of the
    // world, so both bodies read "lit". Measured 2026-09-20; one source now.
    const UThermalObjectComponent* SunSrc = Subsys->FindDirectionalSource();
    if (!SunSrc) { AddError(TEXT("no directional source after SpawnSun")); return false; }
    const FVector SunDirToward = SunSrc->GetEffectiveDirectionOrPosition().GetSafeNormal();
    TestEqual(TEXT("the engine's toward-sun vector has the elevation this test set"),
              (float)SunDirToward.Z, SinElev, 1.e-4f);
    UMaterialInstanceDynamic* SphereMID =
        Sensor->EnsureMemberMID(Pooled, Sphere, PooledMID, SunDirToward, /*bActorBound=*/false);
    if (!SphereMID) { AddError(TEXT("EnsureMemberMID minted no member MID")); return false; }

    const FThermalLevelKey SphereKey = RS::Thermal::MakeMemberKey(Pooled.Key, Sphere);
    const FThermalLevel*   SphereLevel = Subsys->GetLevel(SphereKey);
    if (!SphereLevel) { AddError(TEXT("the mint registered no member level")); return false; }

    const FThermalEnvironment Env = Subsys->GetEnvironmentAt(Sphere->GetActorLocation());

    // (a) THE PUSH ITSELF. `SolarSurfaceGain_C * sin^(k-1)`, with NO alpha (the shader multiplies
    // its own `SolarAbsorptivity` in per pixel) and NO second sin(elev).
    const float PushedGain = SphereMID->K2_GetScalarParameterValue(TEXT("SolarGain_C"));
    TestEqual(FString::Printf(
        TEXT("[elev %.0f] a member MID's pattern gain is the ATMOSPHERIC half of the solar "
             "factor: SolarSurfaceGain_C * sin^(k-1) = %.4f (the old sin^k form would push %.4f)"),
        ElevDeg, Env.SolarSurfaceGain_C * Atm, Env.SolarSurfaceGain_C * Elev),
        PushedGain, Env.SolarSurfaceGain_C * Atm, 1.e-3f);

    // (b) THE SAME STATEMENT AS A TEMPERATURE -- the one that says WHY (a) is the right number.
    // The shader writes `T = BaseT_C + alpha*Gain*(sat(N.Sun)*Vis - PatternMean)`, so a fully
    // SHADED pixel of this mesh renders `BaseT_C - alpha*Gain*PatternMean`. With the gain above
    // and `PatternMean` == the level's own `m`, that is exactly `T - DeltaSolar_C`: the no-sun
    // equilibrium the solver would have given this key. One solar model read at both ends.
    //
    // Guarded on the profile's two gains being equal -- the level uses SolarBulkGain_C and the
    // pattern SolarSurfaceGain_C, and the identity is about the MODEL, not about an accident of
    // the bare FThermalEnvironment defaults (20 vs 15).
    FThermalInputsProvenance Prov;
    const FThermalEqInputs In = Subsys->ResolveLevelInputs(SphereKey, *SphereLevel, &Prov);
    TestEqual(TEXT("PRECONDITION: the profile authors ONE solar gain -- the level's "
                   "SolarBulkGain_C and the pattern's SolarSurfaceGain_C are equal, without "
                   "which the two ends below are about two different models"),
              Env.SolarBulkGain_C, Env.SolarSurfaceGain_C, 1.e-3f);

    const float PatternMean = SphereMID->K2_GetScalarParameterValue(TEXT("PatternMean"));
    const float BaseT_C     = SphereMID->K2_GetScalarParameterValue(TEXT("BaseT_C"));
    const float ShadedEnd   = BaseT_C - Mat.SolarAbsorptivity * PushedGain * PatternMean;
    TestEqual(TEXT("the member MID's PatternMean is its level's own m, so the two halves speak "
                   "about one surface"),
              PatternMean, Prov.SolarShapeFactor, 1.e-4f);
    TestEqual(FString::Printf(
        TEXT("a SHADED pixel of the member renders its level's own no-sun equilibrium: "
             "BaseT_C - alpha*Gain*PatternMean == T - DeltaSolar_C (%.4f, delta_solar %.4f)"),
        SphereLevel->T_C - In.DeltaSolarC, In.DeltaSolarC),
        ShadedEnd, SphereLevel->T_C - In.DeltaSolarC, 1.e-2f);

    // ---- (c) THE OTHER PUSH SITES, which nothing else refereed (ADR-0027 decision 6) -------
    // Until 2026-09-20 reverting the POOLED push or the BOUND per-actor push failed no test and
    // no stage: S14 only ever reads a MEMBER MID's pixels. Both are asserted here against the
    // same analytic number, so a revert of either line is red.
    {
        // The ambient pool is built by InitializeMaterialMode, which this test does not run (it
        // wants a render target). Built directly instead -- it needs only the pass material.
        Sensor->BuildAmbientFallbackMID();
        // The POOLED push reads `CapturedEnvironment` (the snapshot PerformCapture takes at the
        // sensor), NOT a live resolve -- so without this it pushes the bare FThermalEnvironment
        // default's SolarSurfaceGain_C of 15 and the assertion fails against the profile's 35.
        // Set here exactly as PerformCapture sets it.
        Sensor->CapturedEnvironment = Subsys->GetEnvironmentAt(Sensor->GetComponentLocation());
        Sensor->PushPerActorEnvironmentToMIDs();
        const float Want = Env.SolarSurfaceGain_C * Atm;

        // POOLED: the ambient fallback MID (the untagged-mesh pool). Its key is a LEVEL, so its
        // SunVis is 1 by contract section 3 and the gain is the bare atmospheric form.
        if (UMaterialInstanceDynamic* Ambient = Sensor->AmbientFallbackMID)
        {
            TestEqual(TEXT("the POOLED (ambient) MID's gain is the atmospheric form too -- "
                           "reverting that push line is now red"),
                      Ambient->K2_GetScalarParameterValue(TEXT("SolarGain_C")), Want, 1.e-3f);
        }
        else
        {
            AddError(TEXT("no AmbientFallbackMID -- the pooled-push assertion could not run"));
        }

        // BOUND, LIT vs CAST-SHADED: the pair that fences decision 6b. Same material, same sun;
        // the ONLY difference is a blocker between the shaded one and the sun. The SOLVER traces
        // that and publishes it as `LastSolvedSunVisibility`; the push must carry the SAME
        // number, or the shaded body renders BELOW its own no-sun equilibrium -- measured on S09
        // at 8am as boulder_shade 11.62 C against a solver value of 16.65.
        struct FBound { UMaterialInstanceDynamic* MID = nullptr; UThermalObjectComponent* Comp = nullptr; };
        auto BindAt = [&](const FVector& Loc, bool bWithComponent) -> FBound
        {
            FBound Out;
            AStaticMeshActor* A = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Cube.Cube"),
                                            FVector(1.0f), Loc);
            if (!A) { return Out; }
            if (bWithComponent)
            {
                UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(A);
                C->SolarAbsorptivity = 0.8f;
                C->Emissivity        = 0.95f;
                A->AddInstanceComponent(C);
                C->RegisterComponent();
                // AFTER RegisterComponent, and NOT optional: an instance component registered
                // with no attach parent does NOT inherit its actor's transform (the same UE fact
                // SpawnSun above relies on). Left at the origin, every receiver traces from
                // (0,0,0) -- through the sphere -- and BOTH bodies read SunVis 0, which looks
                // exactly like the assertion passing for the wrong reason. Measured 2026-09-20:
                // lit 0.0000 alongside shaded.
                C->SetWorldLocation(Loc);
                Out.Comp = C;
            }
            else
            {
                // No component, not fixed, no texture => `bUsesTier1` (ThermalSensor ~2831), the
                // ActorOverride-LEVEL branch. Tagged so the bind path takes it.
                A->Tags.Add(FName(TEXT("RS_Thermal=eps=0.9")));
            }
            if (Sensor->ApplyMaterialModeBindingToActor(A) != EThermalBindOutcome::Bound)
            {
                return Out;
            }
            for (const FThermalMaterialModeBinding& B : Sensor->ActorMIDBindings)
            {
                if (B.Actor.Get() == A) { Out.MID = B.MID; break; }
            }
            return Out;
        };

        // The sun is toward -X at 35 deg (read from the engine above). The blocker sits ON that
        // ray 40 m sunward of the shaded body -- computed, not eyeballed. The lit body is far
        // away on the other side, where the same ray passes hundreds of metres overhead.
        const FVector ShadedLoc(400000.0, 0.0, 0.0);
        const FBound Lit    = BindAt(FVector(-400000.0, 0.0, 0.0), /*bWithComponent=*/true);
        const FBound Shaded = BindAt(ShadedLoc,                    /*bWithComponent=*/true);
        // A TIER-1 body at the SAME occluded spot: no component, so its base is an ActorOverride
        // level, and levels resolve SunVis 1 by contract section 3 (occlusion is the material's
        // per-pixel ShadowVis for them). Its gain must therefore NOT be zeroed -- the branch
        // that would be wrong to "fix" by symmetry.
        const FBound Tier1  = BindAt(ShadedLoc + FVector(0.0, 5000.0, 0.0), /*bWithComponent=*/false);
        AStaticMeshActor* Blocker = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Cube.Cube"),
                                              FVector(50.0f), ShadedLoc + SunDirToward * 40000.0);
        if (!Lit.MID || !Lit.Comp || !Shaded.MID || !Shaded.Comp || !Tier1.MID || !Blocker)
        {
            AddError(TEXT("could not build the lit / cast-shaded / tier-1 trio -- 6b unfenced"));
            return false;
        }

        // THE SOLVE, which is what publishes `LastSolvedSunVisibility`. Without it both
        // components sit at the 1.0 initialiser and the shaded assertion would pass vacuously --
        // exactly the "green for the wrong reason" this rig exists to avoid.
        Subsys->ResolveComponentInputs(Lit.Comp,
                                       Subsys->GetEnvironmentAt(Lit.Comp->GetComponentLocation()));
        Subsys->ResolveComponentInputs(Shaded.Comp,
                                       Subsys->GetEnvironmentAt(Shaded.Comp->GetComponentLocation()));
        const float LitVis    = Lit.Comp->LastSolvedSunVisibility;
        const float ShadedVis = Shaded.Comp->LastSolvedSunVisibility;
        AddInfo(FString::Printf(TEXT("solver SunVis: lit %.4f, cast-shaded %.4f"), LitVis, ShadedVis));
        TestEqual(TEXT("the SOLVER sees the lit body in full sun"), LitVis, 1.0f, 1.e-3f);
        // The rig only means something if the blocker actually blocked. A geometry slip here
        // (wrong sun sign, occluder off the ray) leaves this at 1 and is caught as a rig error
        // rather than silently making the next assertion trivial.
        TestEqual(TEXT("the SOLVER sees the blocker occlude the shaded body -- otherwise the "
                       "link assertion below proves nothing"), ShadedVis, 0.0f, 1.e-3f);

        Sensor->PushPerActorEnvironmentToMIDs();
        const float LitGain    = Lit.MID->K2_GetScalarParameterValue(TEXT("SolarGain_C"));
        const float ShadedGain = Shaded.MID->K2_GetScalarParameterValue(TEXT("SolarGain_C"));
        const float Tier1Gain  = Tier1.MID->K2_GetScalarParameterValue(TEXT("SolarGain_C"));
        AddInfo(FString::Printf(TEXT("pushed gains: lit %.4f, cast-shaded %.4f, tier1 %.4f, want %.4f"),
                                LitGain, ShadedGain, Tier1Gain, Want));

        // THE LINK, asserted against the component's stored value rather than against a literal:
        // breaking it (pushing a hard 1.0f instead of reading the field) makes the shaded case
        // red, and re-tracing independently would show up here as a disagreement.
        TestEqual(TEXT("a BOUND per-actor MID's gain is the atmospheric gain scaled by the "
                       "SunVis THE SOLVER STORED for it -- lit"),
                  LitGain, Want * LitVis, 1.e-3f);
        TestEqual(TEXT("...and cast-shaded, so its pattern cannot push it below the no-sun "
                       "equilibrium its own level was solved at (ADR-0027 decision 6b)"),
                  ShadedGain, Want * ShadedVis, 1.e-3f);
        TestEqual(TEXT("a TIER-1 (ActorOverride level) body at the SAME occluded spot keeps the "
                       "full gain -- levels resolve SunVis 1 by contract section 3, and zeroing "
                       "it by symmetry would be wrong"),
                  Tier1Gain, Want, 1.e-3f);
    }

    // ---- (d) THE LANDSCAPE MPC PUSH carries its level's SOLAR DILUTION (ADR-0028 dec. 6) ----
    // The landscape is the one key with ground beneath it, so it is the one key whose solar rise
    // the blend shrinks: `T_eq` gains `delta_solar * W_env/H`, not `delta_solar`. Its pattern is
    // zero-mean about that level, so `Land_SolarGain_C` has to shrink by the SAME ratio or a
    // fully shaded terrain pixel renders below the no-sun equilibrium the solver computed -- the
    // identical defect 6b fixed on the bound-actor path, by a different route.
    //
    // No ALandscape is spawned (a NullRHI transient world has none), so `Land_BaseT_C` and
    // `Land_PatternMean` take their no-landscape fallbacks. That is deliberate and sufficient:
    // this assertion is about the GAIN's factors, and the level it reads is registered here by
    // hand under the same key `RS::Thermal::MakeLandscapeKey` mints.
    {
        const FThermalLevelKey LandKey = RS::Thermal::MakeLandscapeKey();
        FMaterialThermal LandMat;
        LandMat.Emissivity               = 0.95f;
        LandMat.SolarAbsorptivity        = 0.8f;
        LandMat.SkyViewFactor            = 1.0f;
        LandMat.ThermalInertia           = EThermalInertia::Slow;
        LandMat.GroundThermalInertia_tiu = 1000.0f;   // the shipped landscape default
        Subsys->RegisterLevel(LandKey, LandMat, FVector::ZeroVector);
        Subsys->AdvanceLevels(Subsys->GetThermalSeconds());   // cold start => the seed publishes

        const FThermalLevel* LandLevel = Subsys->GetLevel(LandKey);
        if (!LandLevel) { AddError(TEXT("the landscape level did not register")); return false; }

        // The dilution must be REAL, or the assertion below passes against a factor of 1 and
        // proves nothing -- the same rig-check discipline as the blocker test above.
        FThermalEqInputs LandIn = Subsys->ResolveLevelInputs(LandKey, *LandLevel);
        FThermalEqDetail LandDetail;
        ComputeEquilibrium_C(LandIn, nullptr, &LandDetail);
        AddInfo(FString::Printf(TEXT("landscape: h_g=%.4f W/m2K, T_deep=%.3f C, dilution=%.5f, "
                                     "delta_solar=%.4f -> realised %.4f C"),
                                LandIn.GroundHWPerM2K, LandIn.TDeepC, LandDetail.SolarDilution,
                                LandIn.DeltaSolarC, LandDetail.SolarRiseC));
        TestTrue(FString::Printf(TEXT("PRECONDITION: the ground term really dilutes this level "
                                      "(%.5f < 0.9), so the push below has something to carry"),
                                 LandDetail.SolarDilution),
                 LandDetail.SolarDilution < 0.9f);
        TestEqual(TEXT("the level PUBLISHED the dilution its own solve used -- one source, read "
                       "by the sensor rather than re-derived"),
                  LandLevel->LastSolvedSolarDilution, LandDetail.SolarDilution, 1.e-4f);

        Sensor->LandscapeLevelKey = LandKey;
        // The terrain's values as the table's scene line carries them (MF_ThermalScene reads them there).
        RS::Thermal::Branch::FSceneValues Land;
        Sensor->ComputeLandscapePassValues(Land);
        const float PushedLandGain = Land.LandSolarGain_C;
        const float WantLand = Env.SolarSurfaceGain_C * LandMat.SolarAbsorptivity * Atm
                             * LandLevel->LastSolvedSolarDilution;
        const float WantUndiluted = Env.SolarSurfaceGain_C * LandMat.SolarAbsorptivity * Atm;
        TestEqual(FString::Printf(
            TEXT("Land_SolarGain_C = G_surface * alpha_land * sin^(k-1) * DILUTION = %.4f "
                 "(undiluted would push %.4f -- ADR-0028 decision 6)"), WantLand, WantUndiluted),
            PushedLandGain, WantLand, 1.e-3f);

        // No landscape, no env-field bake: this world has none, so with a field texture wired the push
        // must still leave the weather term off (the bake cost a consumer ~35 ms a capture; NOTE at
        // UThermalSensor::ComputeLandscapePassValues).
        TestNotNull(TEXT("the sensor has a field texture wired (else the check below proves nothing)"),
                    Sensor->Config.EnvFieldRT.Get());
        const float PushedEnvActive = Land.LandEnvFieldActive;
        TestEqual(TEXT("Land_EnvFieldActive = 0 in a world with no landscape (no bake)"), PushedEnvActive, 0.0f);
    }

    // ---- (e) THE POOLED AND MEMBER PUSHES CARRY IT TOO (ADR-0029 decision 3) ---------------
    // ADR-0028 left every MESH push at an implicit 1 with a NOTE saying it was one multiply
    // when a mesh key stopped having a dilution of exactly 1. ADR-0029 is where it stops:
    // `AirCouplingScale` puts an extra weight on a foliage level, and decision 4 lets a mesh
    // level carry a ground term as well. A pattern is zero-mean about its level, so both
    // pushes have to shrink with the level's own solar rise or the shaded end of every shrub
    // renders below the no-sun equilibrium the solver computed -- the ADR-0027 6b defect
    // again, on the last two paths that did not have it.
    //
    // RED, measured 2026-09-21 by deleting the `* Dilution` from both pushes
    // (AutomationAir_RED4_pushes_and_landscape_only_ground.log): the pooled inline MID
    // pushed 33.1076 against 9.4535 owed and the member MID 33.1076 against 9.4058 -- a
    // factor of 3.5, which on this shrub is 4.74 C of rendered shaded temperature (13.2648
    // against the 18.0096 its own level was solved at).
    {
        // A foliage material: the SAME pool shape as (a)-(c), differing only in the coupling,
        // so any move below is attributable to that one field.
        FMaterialThermal Foliage = MakeMat(0.8f);
        Foliage.AirCouplingScale = 7.0f;               // M1's Mediterranean pine and scrub

        UMaterialInstanceDynamic* FoliagePooledMID = Sensor->GetOrCreateInlineMID(Foliage);
        if (!FoliagePooledMID) { AddError(TEXT("no pooled MID for the foliage material")); return false; }

        FThermalPooledSlot FoliageSlot;
        FoliageSlot.Key     = RS::Thermal::MakeInlineKey(Foliage.LevelHash());
        FoliageSlot.Mat     = Foliage;
        FoliageSlot.bPooled = true;

        // A SECOND sphere, so the member key is this actor's and not the one (a) already made.
        AStaticMeshActor* Shrub = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"),
                                            FVector(1.0f), FVector(0.0f, 20000.0f, 0.0f));
        if (!Shrub) { AddError(TEXT("could not spawn the shrub")); return false; }
        UMaterialInstanceDynamic* ShrubMID =
            Sensor->EnsureMemberMID(FoliageSlot, Shrub, FoliagePooledMID, SunDirToward,
                                    /*bActorBound=*/false);
        if (!ShrubMID) { AddError(TEXT("EnsureMemberMID minted no member MID for the shrub")); return false; }

        // The levels must be SOLVED before either push, or both read the 1.0 initialiser and
        // the assertions pass against the defect.
        Subsys->AdvanceLevels(Subsys->GetThermalSeconds());
        Sensor->CapturedEnvironment = Subsys->GetEnvironmentAt(Sensor->GetComponentLocation());
        Sensor->PushPerActorEnvironmentToMIDs();

        const FThermalLevel* PooledLevel = Subsys->GetLevel(FoliageSlot.Key);
        const FThermalLevelKey ShrubKey  = RS::Thermal::MakeMemberKey(FoliageSlot.Key, Shrub);
        const FThermalLevel* ShrubLevel  = Subsys->GetLevel(ShrubKey);
        if (!PooledLevel || !ShrubLevel) { AddError(TEXT("a foliage level is missing")); return false; }

        AddInfo(FString::Printf(
            TEXT("foliage (AirCouplingScale 7): pooled dilution %.5f T=%.3f; member dilution "
                 "%.5f T=%.3f"),
            PooledLevel->LastSolvedSolarDilution, PooledLevel->T_C,
            ShrubLevel->LastSolvedSolarDilution, ShrubLevel->T_C));

        // The rig only means something if the coupling really diluted these levels.
        TestTrue(FString::Printf(TEXT("PRECONDITION: the air coupling dilutes the POOLED level "
                                      "(%.5f < 0.5)"), PooledLevel->LastSolvedSolarDilution),
                 PooledLevel->LastSolvedSolarDilution < 0.5f);
        TestTrue(FString::Printf(TEXT("PRECONDITION: ...and the MEMBER level (%.5f < 0.5)"),
                                 ShrubLevel->LastSolvedSolarDilution),
                 ShrubLevel->LastSolvedSolarDilution < 0.5f);

        const float BaseWant = Env.SolarSurfaceGain_C * Atm;
        TestEqual(FString::Printf(
            TEXT("a POOLED (inline) MID's gain carries ITS level's dilution: %.4f, not the "
                 "undiluted %.4f (ADR-0029 decision 3)"),
            BaseWant * PooledLevel->LastSolvedSolarDilution, BaseWant),
            FoliagePooledMID->K2_GetScalarParameterValue(TEXT("SolarGain_C")),
            BaseWant * PooledLevel->LastSolvedSolarDilution, 1.e-3f);
        TestEqual(FString::Printf(
            TEXT("...and a MEMBER MID's carries its OWN level's: %.4f"),
            BaseWant * ShrubLevel->LastSolvedSolarDilution),
            ShrubMID->K2_GetScalarParameterValue(TEXT("SolarGain_C")),
            BaseWant * ShrubLevel->LastSolvedSolarDilution, 1.e-3f);

        // THE SAME STATEMENT AS A TEMPERATURE, which is why the factor is the right one: a
        // fully shaded pixel of the shrub renders its level's own no-sun equilibrium, exactly
        // as (b) asserts for an undiluted member. `DeltaSolarC * dilution` is the REALISED
        // rise -- what the blend actually gave this level -- so the pattern is zero-mean
        // about the temperature the solver produced, not about the one it was handed.
        const FThermalEqInputs ShrubIn = Subsys->ResolveLevelInputs(ShrubKey, *ShrubLevel);
        FThermalEqDetail ShrubDet;
        ComputeEquilibrium_C(ShrubIn, nullptr, &ShrubDet);
        const float ShrubShaded = ShrubMID->K2_GetScalarParameterValue(TEXT("BaseT_C"))
            - Foliage.SolarAbsorptivity
              * ShrubMID->K2_GetScalarParameterValue(TEXT("SolarGain_C"))
              * ShrubMID->K2_GetScalarParameterValue(TEXT("PatternMean"));
        TestEqual(FString::Printf(
            TEXT("a SHADED pixel of the diluted member still renders its level's no-sun "
                 "equilibrium: T - solar_rise_c = %.4f (delta_solar %.4f, realised %.4f)"),
            ShrubLevel->T_C - ShrubDet.SolarRiseC, ShrubIn.DeltaSolarC, ShrubDet.SolarRiseC),
            ShrubShaded, ShrubLevel->T_C - ShrubDet.SolarRiseC, 2.e-2f);

        // ---- (f) THE OTHER THREE LEVEL-BACKED PUSHES -------------------------------------
        // (e) above fences the INLINE-pooled and MEMBER sites only. The TYPE push is the one
        // M1 actually renders its canopy through, the CLASS push is S07's auto-realism path,
        // and the BOUND `bUsesTier1` push is an ActorOverride level — all three are level-
        // backed and all three were unfenced until this block. Each is red on its own line
        // when its `* Dilution` is deleted (measured below).
        //
        // The pools are built from a library / palette asset that a NullRHI transient world
        // has not got, so the MIDs and their levels are installed directly, exactly as
        // `BuildMaterialTypeMIDs` / `BuildClassFallbackMIDs` would install them. This test is
        // a friend of UThermalSensor for that reason.
        const float BaseWantF = Env.SolarSurfaceGain_C * Atm;

        // TYPE — M1's own path (`Vegetation` with AirCouplingScale 7).
        UMaterialInstanceDynamic* TypeMID = Sensor->CreateThermalMID(
            Foliage.Emissivity, Foliage.SolarAbsorptivity,
            Foliage.FixedTemperature_C, Foliage.bFixedTemperature);
        const FThermalLevelKey TypeKey = RS::Thermal::MakeTypeKey(FName(TEXT("Foliage")));
        if (TypeMID)
        {
            Sensor->MaterialTypeMIDs.Add(FName(TEXT("Foliage")), TypeMID);
            Subsys->RegisterLevel(TypeKey, Foliage, FVector::ZeroVector);
        }

        // CLASS — the ADR-0010 auto-realism pool. Needs a palette, because the push reads the
        // class's `GetEffectiveMaterialThermal()`; one entry is enough.
        USemanticPaletteAsset* Palette = NewObject<USemanticPaletteAsset>(Fx.World);
        FSemanticClassEntry Entry(9, TEXT("Vegetation"), FColor(107, 142, 35));
        Entry.Thermal = Foliage;
        Palette->Classes.Add(Entry);
        FString Why;   // the world's data asset (RS ADR-0051); the sensor is never started
        TestTrue(TEXT("precondition: the world takes the palette"),
            Fx.World->GetSubsystem<USensorWorldSubsystem>()->SetLabelDefinition(Palette, TEXT("RS_Seg="), Why));
        UMaterialInstanceDynamic* ClassMID = Sensor->CreateThermalMID(
            Foliage.Emissivity, Foliage.SolarAbsorptivity,
            Foliage.FixedTemperature_C, Foliage.bFixedTemperature);
        const FThermalLevelKey ClassKey = RS::Thermal::MakeClassKey(9);
        if (ClassMID)
        {
            Sensor->ClassFallbackMIDs.Add(9, ClassMID);
            Subsys->RegisterLevel(ClassKey, Foliage, FVector::ZeroVector);
        }

        // BOUND, TIER-1 — an ActorOverride LEVEL. Bound first (which registers the key from
        // the tag), then RE-registered with the coupled material, because the bind path is
        // what decides the binding's shape and the material is what this assertion is about.
        // NOTE: this is the C++/Blueprint route — a level whose `AirCouplingScale` was set
        // directly. No tag KEY sets it (`ParseMaterialThermalOverride` still has no
        // `aircoupling=`), but a tag's first positional token may name a PRESET, and since
        // ADR-0029 decision 5 the `Vegetation` preset ships 4 — so the authored route is
        // live too. Block (g) below drives exactly that, through the tag and nothing else.
        AStaticMeshActor* TaggedShrub = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Cube.Cube"),
                                                  FVector(1.0f), FVector(0.0f, 60000.0f, 0.0f));
        UMaterialInstanceDynamic* BoundMID = nullptr;
        FThermalLevelKey BoundKey;
        if (TaggedShrub)
        {
            TaggedShrub->Tags.Add(FName(TEXT("RS_Thermal=eps=0.97")));
            if (Sensor->ApplyMaterialModeBindingToActor(TaggedShrub) == EThermalBindOutcome::Bound)
            {
                for (const FThermalMaterialModeBinding& B : Sensor->ActorMIDBindings)
                {
                    if (B.Actor.Get() == TaggedShrub && B.bUsesTier1) { BoundMID = B.MID; break; }
                }
                BoundKey = RS::Thermal::MakeActorOverrideKey(TaggedShrub);
                Subsys->RegisterLevel(BoundKey, Foliage, TaggedShrub->GetActorLocation());
            }
        }

        if (!TypeMID || !ClassMID || !BoundMID)
        {
            AddError(TEXT("could not build the type / class / bound-tier1 trio — three "
                          "level-backed pushes left unfenced"));
            return false;
        }

        // Solve, then push, then read the three gains back.
        Subsys->AdvanceLevels(Subsys->GetThermalSeconds());
        Sensor->PushPerActorEnvironmentToMIDs();

        struct FSite { const TCHAR* What; UMaterialInstanceDynamic* MID; FThermalLevelKey Key; };
        const FSite Sites[] = {
            { TEXT("TYPE (the path M1's canopy renders through)"),      TypeMID,  TypeKey  },
            { TEXT("CLASS (S07's auto-realism pool)"),                  ClassMID, ClassKey },
            { TEXT("BOUND bUsesTier1 (an ActorOverride level)"),        BoundMID, BoundKey },
        };
        for (const FSite& Site : Sites)
        {
            const FThermalLevel* Lv = Subsys->GetLevel(Site.Key);
            if (!Lv) { AddError(FString::Printf(TEXT("no level for %s"), Site.What)); continue; }
            AddInfo(FString::Printf(TEXT("%s: dilution %.5f, T=%.3f, pushed gain %.4f"),
                                    Site.What, Lv->LastSolvedSolarDilution, Lv->T_C,
                                    Site.MID->K2_GetScalarParameterValue(TEXT("SolarGain_C"))));
            TestTrue(FString::Printf(TEXT("PRECONDITION: %s is really diluted (%.5f < 0.5)"),
                                     Site.What, Lv->LastSolvedSolarDilution),
                     Lv->LastSolvedSolarDilution < 0.5f);
            TestEqual(FString::Printf(
                TEXT("%s carries its level's dilution: %.4f, not the undiluted %.4f"),
                Site.What, BaseWantF * Lv->LastSolvedSolarDilution, BaseWantF),
                Site.MID->K2_GetScalarParameterValue(TEXT("SolarGain_C")),
                BaseWantF * Lv->LastSolvedSolarDilution, 1.e-3f);
        }
    }

    // ---- (g) THE SAME BOUND PUSH, REACHED FROM AN AUTHORED TAG ----------------------------
    // (f)'s bound site sets the coupling from C++, which is the route that existed while the
    // `Vegetation` preset shipped a scale of 1. ADR-0029 decision 5 now ships it at 4, and the
    // tag grammar's first positional token may be a PRESET NAME -- `InOut =
    // GetThermalPresetProperties(P)` stamps the WHOLE struct, coupling included. So
    // `RS_Thermal=vegetation` and nothing else is enough to mint an ActorOverride level whose
    // solar gain must be diluted, and the decision-3 multiply is live in a shipped scene.
    //
    // NOTHING IS REGISTERED BY HAND HERE. That is the point of the block: the material under
    // test is whatever `ApplyMaterialModeBindingToActor` resolved off the tag, so if a later
    // edit puts the preset back to 1 this block goes RED on its PRECONDITION (dilution < 1)
    // rather than quietly testing a no-op -- which is how the earlier defensive wording got
    // written. RED, the same way (f) is: delete the `* Dilution` from the `bUsesTier1` branch.
    {
        AStaticMeshActor* TagShrub = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Cube.Cube"),
                                               FVector(1.0f), FVector(0.0f, 80000.0f, 0.0f));
        if (!TagShrub) { AddError(TEXT("could not spawn the tag-only shrub")); return false; }
        TagShrub->Tags.Add(FName(TEXT("RS_Thermal=vegetation")));

        if (Sensor->ApplyMaterialModeBindingToActor(TagShrub) != EThermalBindOutcome::Bound)
        {
            AddError(TEXT("RS_Thermal=vegetation did not bind — the authored route to a "
                          "coupled ActorOverride level is unfenced"));
            return false;
        }
        UMaterialInstanceDynamic* TagMID = nullptr;
        for (const FThermalMaterialModeBinding& B : Sensor->ActorMIDBindings)
        {
            if (B.Actor.Get() == TagShrub && B.bUsesTier1) { TagMID = B.MID; break; }
        }
        if (!TagMID)
        {
            AddError(TEXT("the tagged actor bound but is not bUsesTier1 — no ActorOverride "
                          "level, so this block would prove nothing"));
            return false;
        }

        const FThermalLevelKey TagKey = RS::Thermal::MakeActorOverrideKey(TagShrub);
        Subsys->AdvanceLevels(Subsys->GetThermalSeconds());
        Sensor->PushPerActorEnvironmentToMIDs();

        const FThermalLevel* TagLv = Subsys->GetLevel(TagKey);
        if (!TagLv) { AddError(TEXT("no ActorOverride level for the tagged actor")); return false; }

        // The tag really carried the preset's coupling — asserted on the LEVEL's own material,
        // so a silent fall-back to the struct default cannot pass as "the preset ships 4".
        AddInfo(FString::Printf(
            TEXT("RS_Thermal=vegetation -> level scale %.2f, dilution %.5f, T=%.3f, "
                 "pushed gain %.4f"),
            TagLv->Mat.AirCouplingScale, TagLv->LastSolvedSolarDilution, TagLv->T_C,
            TagMID->K2_GetScalarParameterValue(TEXT("SolarGain_C"))));
        TestEqual(TEXT("the TAG alone stamps the Vegetation preset's AirCouplingScale onto an "
                       "ActorOverride level (ADR-0029 decision 5 — the preset ships 4)"),
                  TagLv->Mat.AirCouplingScale, 4.0f, 1.e-4f);
        TestTrue(FString::Printf(TEXT("PRECONDITION: the tag's level is really diluted "
                                      "(%.5f < 1) — a scale of 1 would make this block a no-op"),
                                 TagLv->LastSolvedSolarDilution),
                 TagLv->LastSolvedSolarDilution < 0.99f);
        TestEqual(FString::Printf(
            TEXT("the bound bUsesTier1 push carries that level's dilution: %.4f, not the "
                 "undiluted %.4f — from a TAG, not from C++"),
            Env.SolarSurfaceGain_C * Atm * TagLv->LastSolvedSolarDilution,
            Env.SolarSurfaceGain_C * Atm),
            TagMID->K2_GetScalarParameterValue(TEXT("SolarGain_C")),
            Env.SolarSurfaceGain_C * Atm * TagLv->LastSolvedSolarDilution, 1.e-3f);
    }

    return true;
}

// ---------------------------------------------------------------------------------------------
// One pattern-mean measurement per ACTOR per push
// ---------------------------------------------------------------------------------------------
// An actor with several member keys (one per material type it carries — M1's foliage actor has
// three) used to be measured once per KEY on every capture, and each measurement re-hashes the
// actor's whole component set just to find its cached table. The push now measures each actor
// once; every member MID of it must still carry exactly the number a direct measurement gives.
// RED (memo removed, 2026-09-26): 3 calls for 2 actors.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeMemberPushMeasuresOnceTest,
    "RealisticSensors.Thermal.SolarShape.MemberPushMeasuresOnce",
    TestFlags)
bool FRSThermalSolarShapeMemberPushMeasuresOnceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    // Not overhead: at 60 deg a sphere and a plane read different means, so a member MID that took
    // the wrong actor's memo entry would show.
    SpawnSun(Fx.World, 60.0f);
    const UThermalObjectComponent* Sun = Subsys->FindDirectionalSource();
    if (!Sun) { AddError(TEXT("no directional source after SpawnSun")); return false; }
    const FVector SunDirToward = Sun->GetEffectiveDirectionOrPosition().GetSafeNormal();   // as the push resolves it

    AStaticMeshActor* Sphere = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"), FVector(1.0f));
    AStaticMeshActor* Plane  = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Plane.Plane"), FVector(1.0f),
                                         FVector(100000.0f, 0.0f, 0.0f));
    if (!Sphere || !Plane) { AddError(TEXT("could not spawn the sphere/plane rig")); return false; }

    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial -- no MID can be minted."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    // Two pooled keys (two inline materials stand in for two library types, as in MemberLevels).
    auto MakePooled = [Sensor](float Alpha, UMaterialInstanceDynamic*& OutMID) -> FThermalPooledSlot
    {
        const FMaterialThermal Mat = MakeMat(Alpha);
        OutMID = Sensor->GetOrCreateInlineMID(Mat);
        FThermalPooledSlot Pooled;
        Pooled.Key     = RS::Thermal::MakeInlineKey(Mat.LevelHash());
        Pooled.Mat     = Mat;
        Pooled.bPooled = true;
        return Pooled;
    };
    UMaterialInstanceDynamic* PooledMIDA = nullptr;
    UMaterialInstanceDynamic* PooledMIDB = nullptr;
    const FThermalPooledSlot PooledA = MakePooled(0.8f, PooledMIDA);
    const FThermalPooledSlot PooledB = MakePooled(0.3f, PooledMIDB);
    if (!PooledMIDA || !PooledMIDB) { AddError(TEXT("GetOrCreateInlineMID minted nothing")); return false; }

    // The sphere is a member of BOTH keys, the plane of one: three member MIDs, two actors.
    Sensor->EnsureMemberMID(PooledA, Sphere, PooledMIDA, SunDirToward, /*bActorBound=*/false);
    Sensor->EnsureMemberMID(PooledB, Sphere, PooledMIDB, SunDirToward, /*bActorBound=*/false);
    Sensor->EnsureMemberMID(PooledA, Plane,  PooledMIDA, SunDirToward, /*bActorBound=*/false);
    if (Sensor->MemberMIDs.Num() != 3)
    {
        AddError(FString::Printf(TEXT("expected 3 member MIDs, got %d"), Sensor->MemberMIDs.Num()));
        return false;
    }

    Subsys->ConsumePatternMeanCost();
    Sensor->PushPerActorEnvironmentToMIDs();
    const UThermalWorldSubsystem::FPatternMeanCost Cost = Subsys->ConsumePatternMeanCost();
    TestEqual(TEXT("the push measures each ACTOR once: 2 actors, 3 member keys -> 2 measurements"),
              Cost.Calls, 2);

    // Every member MID carries exactly what a direct measurement of ITS actor gives.
    for (const TPair<FThermalLevelKey, FThermalMemberMID>& P : Sensor->MemberMIDs)
    {
        const AActor* Actor = P.Value.Actor.Get();
        if (!P.Value.MID || !Actor) { AddError(TEXT("a member entry lost its MID or actor")); continue; }
        const float Direct = Subsys->ComputeActorSunPatternMean(Actor, SunDirToward);
        TestTrue(FString::Printf(TEXT("member MID of %s: PatternMean is bit-identical to a direct "
                                      "measurement of that actor"), *Actor->GetName()),
                 P.Value.MID->K2_GetScalarParameterValue(TEXT("PatternMean")) == Direct);
    }
    TestFalse(TEXT("...and the two actors' means differ, so a crossed memo entry would show"),
              FMath::IsNearlyEqual(Subsys->ComputeActorSunPatternMean(Sphere, SunDirToward),
                                   Subsys->ComputeActorSunPatternMean(Plane, SunDirToward), 0.05f));
    return true;
}

// ---------------------------------------------------------------------------------------------
// A SHARED value set subtracts the `m` its level is solved with (ADR-0027 2b, amended 2026-12-21).
// ---------------------------------------------------------------------------------------------
// The four shared kinds (class fallback, material type, inline, ambient) are installed as the builders
// install them and pushed as a capture pushes them, at several sun heights, one of them below 14.5 degrees
// (where sin(elev) < 0.25 and the old 0.25 made the set too COOL). Each set's PatternMean must be
// bit-identical to ComputeLevelSolarShapeFactor of its own key, which is the call its level is solved with,
// and that is the flat sheet's sin(elev). An inline set minted while the sun is up carries it from its mint.
// RED before the amendment: every shared set kept the creation default 0.25 at every height.
/** The four shared value sets of one sensor, each with its level key. */
struct FRSThermalSharedSets
{
    TArray<TPair<UMaterialInstanceDynamic*, FThermalLevelKey>> Sets;
};

/** A friend of UThermalSensor: installs the shared sets the two tests below read. */
struct FRSThermalSharedSetsTestAccess
{
    /** Install a class-fallback, a material-type, an inline and the ambient set on `Sensor`, as
     *  BuildClassFallbackMIDs / BuildMaterialTypeMIDs / GetOrCreateInlineMID / BuildAmbientFallbackMID
     *  install them (the library and palette builders want assets a transient world has not got).
     *  @param Test    The running test, for its errors.
     *  @param World   The fixture's world (its label palette is set here).
     *  @param Subsys  Its thermal subsystem.
     *  @param Sensor  The sensor, a friend's.
     *  @param Out     Set to the four sets and their keys.
     *  @return False when one could not be made. */
    static bool Install(FAutomationTestBase& Test, UWorld* World, UThermalWorldSubsystem& Subsys,
                        UThermalSensor& Sensor, FRSThermalSharedSets& Out)
    {
        const FMaterialThermal Mat = MakeMat(0.7f);

        UMaterialInstanceDynamic* TypeMID = Sensor.CreateThermalMID(Mat.Emissivity, Mat.SolarAbsorptivity,
            Mat.FixedTemperature_C, Mat.bFixedTemperature);
        const FThermalLevelKey TypeKey = RS::Thermal::MakeTypeKey(FName(TEXT("Asphalt")));
        if (!TypeMID) { Test.AddError(TEXT("no type set")); return false; }
        Sensor.MaterialTypeMIDs.Add(FName(TEXT("Asphalt")), TypeMID);
        Subsys.RegisterLevel(TypeKey, Mat, FVector::ZeroVector);

        USemanticPaletteAsset* Palette = NewObject<USemanticPaletteAsset>(World);
        FSemanticClassEntry Entry(7, TEXT("Road"), FColor(128, 64, 128));
        Entry.Thermal = Mat;
        Palette->Classes.Add(Entry);
        FString Why;
        if (!World->GetSubsystem<USensorWorldSubsystem>()->SetLabelDefinition(Palette, TEXT("RS_Seg="), Why))
        {
            Test.AddError(FString::Printf(TEXT("the world refused the palette: %s"), *Why));
            return false;
        }
        UMaterialInstanceDynamic* ClassMID = Sensor.CreateThermalMID(Mat.Emissivity, Mat.SolarAbsorptivity,
            Mat.FixedTemperature_C, Mat.bFixedTemperature);
        const FThermalLevelKey ClassKey = RS::Thermal::MakeClassKey(7);
        if (!ClassMID) { Test.AddError(TEXT("no class set")); return false; }
        Sensor.ClassFallbackMIDs.Add(7, ClassMID);
        Subsys.RegisterLevel(ClassKey, Mat, FVector::ZeroVector);

        const FMaterialThermal InlineMat = MakeMat(0.4f);
        UMaterialInstanceDynamic* InlineMID = Sensor.GetOrCreateInlineMID(InlineMat);
        if (!InlineMID) { Test.AddError(TEXT("no inline set")); return false; }

        Sensor.BuildAmbientFallbackMID();
        if (!Sensor.AmbientFallbackMID) { Test.AddError(TEXT("no ambient set")); return false; }

        Out.Sets = { { TypeMID, TypeKey }, { ClassMID, ClassKey },
                     { InlineMID, RS::Thermal::MakeInlineKey(InlineMat.LevelHash()) },
                     { Sensor.AmbientFallbackMID.Get(), RS::Thermal::MakeAmbientKey() } };
        return true;
    }
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeSharedSetPatternMeanTest,
    "RealisticSensors.Thermal.SolarShape.SharedSetPatternMean",
    TestFlags)
bool FRSThermalSolarShapeSharedSetPatternMeanTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }
    UThermalObjectComponent* Sun = SpawnSun(Fx.World, 60.0f);

    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial -- no MID can be minted."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    FRSThermalSharedSets Shared;
    if (!FRSThermalSharedSetsTestAccess::Install(*this, Fx.World, *Subsys, *Sensor, Shared)) { return false; }

    // Minted with the sun 60 degrees up, before any capture's push: the mint itself pushes the level's m.
    const FThermalLevelKey& InlineKey = Shared.Sets[2].Value;
    TestTrue(TEXT("an inline set minted under a sun holds its level's m from its mint"),
             Shared.Sets[2].Key->K2_GetScalarParameterValue(TEXT("PatternMean"))
                 == Subsys->ComputeLevelSolarShapeFactor(InlineKey));

    for (const float Elev : { 5.0f, 12.0f, 30.0f, 60.0f, 90.0f })
    {
        Sun->SetWorldRotation(FRotator(-Elev, 0.0f, 0.0f));
        Sensor->PushPerActorEnvironmentToMIDs();
        const float SinElev = FMath::Sin(FMath::DegreesToRadians(Elev));
        for (const TPair<UMaterialInstanceDynamic*, FThermalLevelKey>& S : Shared.Sets)
        {
            const float Pushed = S.Key->K2_GetScalarParameterValue(TEXT("PatternMean"));
            bool bMeasured = true;
            const float LevelM = Subsys->ComputeLevelSolarShapeFactor(S.Value, &bMeasured);
            const FString Which = FString::Printf(TEXT("[elev %.0f, scope %d class %d name %s]"), Elev,
                (int32)S.Value.Scope, (int32)S.Value.ClassId, *S.Value.Name.ToString());
            TestTrue(FString::Printf(TEXT("%s the set's PatternMean is bit-identical to its level's m"), *Which),
                     Pushed == LevelM);
            TestFalse(FString::Printf(TEXT("%s ...a fallback, not a measurement"), *Which), bMeasured);
            TestEqual(FString::Printf(TEXT("%s ...which is the flat sheet's sin(elev)"), *Which), Pushed, SinElev,
                      1.e-3f);
            TestFalse(FString::Printf(TEXT("%s ...and not the isotropic 0.25"), *Which),
                      FMath::IsNearlyEqual(Pushed, RS::Thermal::IsotropicPatternMean, 0.02f));
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// With NO directional source a shared set keeps the isotropic 0.25, the number it held before the
// amendment: the shader multiplies the pattern by a sun visibility of 0 there, and an unchanged scalar
// keeps every byte of a sunless world as it was. The solve's own answer there is 0; a terrain's line of
// a shared set in material mode keeps reading that 0, as it always has.
// ---------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeSharedSetNoSunTest,
    "RealisticSensors.Thermal.SolarShape.SharedSetNoSun",
    TestFlags)
bool FRSThermalSolarShapeSharedSetNoSunTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }
    if (!TestTrue(TEXT("precondition: no directional source"), Subsys->FindDirectionalSource() == nullptr))
    {
        return false;
    }

    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial -- no MID can be minted."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    FRSThermalSharedSets Shared;
    if (!FRSThermalSharedSetsTestAccess::Install(*this, Fx.World, *Subsys, *Sensor, Shared)) { return false; }
    Sensor->PushPerActorEnvironmentToMIDs();

    for (const TPair<UMaterialInstanceDynamic*, FThermalLevelKey>& S : Shared.Sets)
    {
        const FString Which = FString::Printf(TEXT("[scope %d class %d name %s]"),
            (int32)S.Value.Scope, (int32)S.Value.ClassId, *S.Value.Name.ToString());
        TestTrue(FString::Printf(TEXT("%s no sun: the set keeps exactly the isotropic 0.25"), *Which),
                 S.Key->K2_GetScalarParameterValue(TEXT("PatternMean")) == RS::Thermal::IsotropicPatternMean);
        TestTrue(FString::Printf(TEXT("%s ...while its level is solved with m = 0"), *Which),
                 Subsys->ComputeLevelSolarShapeFactor(S.Value) == 0.0f);
    }
    TestTrue(TEXT("no subsystem: the isotropic 0.25"),
             UThermalSensor::SharedSetPatternMean(nullptr, Shared.Sets[0].Value, true)
                 == RS::Thermal::IsotropicPatternMean);

    // Material mode's terrain line of a shared set reads the solve's 0 without a sun, the number it read before.
    UMaterialInstanceDynamic* const Terrain = Sensor->BranchTerrainSet(*Shared.Sets[0].Key, Shared.Sets[0].Value);
    if (!TestNotNull(TEXT("a terrain line of the type set"), Terrain)) { return false; }
    TestTrue(TEXT("no sun: the terrain's line of a shared set reads the solve's 0"),
             Sensor->BranchLineScalar(*Terrain, TEXT("PatternMean")) == 0.0f);
    TestTrue(TEXT("...and the set's own line its 0.25"),
             Sensor->BranchLineScalar(*Shared.Sets[0].Key, TEXT("PatternMean")) == RS::Thermal::IsotropicPatternMean);
    return true;
}

// ---------------------------------------------------------------------------------------------
// A member level that is HOLDING a non-finite value is not re-seeded by a probe move (review fix,
// 2026-11-01). A held seed keeps the cold-start sentinel so the next advance retries it; the move
// branch of EnsureMemberMID read that sentinel as "armed", logged "cold-started at its equilibrium"
// (false: it was held again) and ran a world-wide RequestColdStart on every move over 1 m.
// RED (2026-11-01, 885b16c0): the "cold-started at its equilibrium" line was logged once on the move.
// ---------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeHeldMemberNotReseededOnMoveTest,
    "RealisticSensors.Thermal.SolarShape.HeldMemberNotReseededOnMove",
    TestFlags)
bool FRSThermalSolarShapeHeldMemberNotReseededOnMoveTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    if (!Fx.World) { AddError(TEXT("Test fixture provided no UWorld.")); return false; }
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }

    SpawnSun(Fx.World, 90.0f);
    const FVector SunDirToward(0.0, 0.0, 1.0);
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial -- nothing can be minted."));
        return false;
    }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;

    const FMaterialThermal Mat = MakeMat(0.8f);
    UMaterialInstanceDynamic* PooledMID = Sensor->GetOrCreateInlineMID(Mat);
    if (!PooledMID) { AddError(TEXT("GetOrCreateInlineMID minted nothing")); return false; }
    FThermalPooledSlot Pooled;
    Pooled.Key     = RS::Thermal::MakeInlineKey(Mat.LevelHash());
    Pooled.Mat     = Mat;
    Pooled.Mat.BulkTempOffset_C = std::numeric_limits<float>::quiet_NaN();   // the member's physics is poisoned
    Pooled.bPooled = true;

    AStaticMeshActor* Mover = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"), FVector(1.0f), FVector::ZeroVector);
    if (!Mover) { AddError(TEXT("could not spawn the rig")); return false; }
    const FThermalLevelKey Key = RS::Thermal::MakeMemberKey(Pooled.Key, Mover);

    // The member's first seed is held (one Error for its ground, one for its surface).
    AddExpectedMessagePlain(TEXT("T_deep_C is not finite (bad input: BulkTempOffsetC)"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("T_C is not finite (bad input: BulkTempOffsetC)"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 1);
    if (!Sensor->EnsureMemberMID(Pooled, Mover, PooledMID, SunDirToward, false))
    {
        AddError(TEXT("the member was not minted at all"));
        return false;
    }
    const FThermalLevel* L = Subsys->GetLevel(Key);
    if (!TestTrue(FString::Printf(TEXT("precondition: the member level holds (surface latch %d, ground latch %d), with its cold-start sentinel kept (%.3f)"),
                                  L ? (int32)L->bHoldingNonFinite : -1, L ? (int32)L->bDeepHoldingNonFinite : -1,
                                  L ? L->LastThermalSeconds : 0.0),
                  L && (L->bHoldingNonFinite || L->bDeepHoldingNonFinite) && L->LastThermalSeconds < 0.0))
    {
        return false;
    }
    const float HeldT = L->T_C;

    RealisticSensorsTests::FTextCapture Reseeded(TEXT("cold-started at its equilibrium"));
    Mover->SetActorLocation(FVector(500.0, 0.0, 0.0));   // 5 m: over the 1 m re-register threshold
    Sensor->EnsureMemberMID(Pooled, Mover, PooledMID, SunDirToward, false);
    TestEqual(TEXT("a held member's probe move logs no cold start"), Reseeded.Num(), 0);
    L = Subsys->GetLevel(Key);
    TestTrue(TEXT("...the probe still follows it"), L && L->EnvProbeLocation.Equals(FVector(500.0, 0.0, 0.0), 1.0));
    TestTrue(TEXT("...and the level still holds its value"), L && L->T_C == HeldT && (L->bHoldingNonFinite || L->bDeepHoldingNonFinite));
    return true;
}

namespace
{
    /** An outside owner of the clock whose sun arc is NaN at 03:00 when bNaN (30° at every other hour),
     *  so a deep seed's 24 samples meet one non-finite hour. No sun of its own. */
    class FSolarShapeArcOwner : public IThermalTimeSource
    {
    public:
        virtual FString GetSourceName() const override { return TEXT("SolarShapeArcOwner"); }
        virtual FSample Sample() override { FSample S; S.TimeOfDayHours = 12.0f; return S; }
        virtual float SunElevationDegAtHour(float Hour) const override
        {
            return (bNaN && Hour == 3.0f) ? std::numeric_limits<float>::quiet_NaN() : 30.0f;
        }
        virtual UThermalObjectComponent* GetSun() const override { return nullptr; }
        bool bNaN = true;
    };
}

// A STALE latch does not swallow the cold start a new material is owed (review fix, 2026-11-01). A member
// level is removed and re-created by a client's pin (no probe, the default material); a solve under a
// NaN-hour arc holds its ground and leaves the deep latch set; the pin is released. The next capture gives
// it its type's (no-ground) material and probe: RegisterLevel re-arms the cold start and now clears the
// latches (a new episode), and the sensor's skip counts a deep latch only for a level that reads its
// ground. The level must seed as it does in a healthy world, bit for bit.
// RED (2026-11-01, 16bed306): the NaN world's level was never seeded and rendered the released pin, 77.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeStaleLatchMemberSeedsTest,
    "RealisticSensors.Thermal.SolarShape.StaleLatchMemberSeeds",
    TestFlags)
bool FRSThermalSolarShapeStaleLatchMemberSeedsTest::RunTest(const FString& Parameters)
{
    struct FRun { bool bOk = false; float T_C = 0.0f; double Last = -2.0; };
    auto Run = [this](bool bNaNHour) -> FRun
    {
        FRun Out;
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
        if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return Out; }
        const TSharedPtr<FSolarShapeArcOwner> Arc = MakeShared<FSolarShapeArcOwner>();
        Arc->bNaN = bNaNHour;
        Subsys->SetTimeSource(Arc);
        const FVector SunDirToward(0.0, 0.0, 1.0);
        UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
        Fx.HostActor->AddInstanceComponent(Sensor);
        Sensor->RegisterComponent();
        if (!Sensor->Config.ThermalPassMaterial) { AddError(TEXT("no ThermalPassMaterial")); return Out; }
        Sensor->Config.SourceMode = EThermalSourceMode::Material;
        const FMaterialThermal Mat = MakeMat(0.8f);   // no ground term
        UMaterialInstanceDynamic* PooledMID = Sensor->GetOrCreateInlineMID(Mat);
        if (!PooledMID) { AddError(TEXT("GetOrCreateInlineMID minted nothing")); return Out; }
        FThermalPooledSlot Pooled;
        Pooled.Key = RS::Thermal::MakeInlineKey(Mat.LevelHash());
        Pooled.Mat = Mat;
        Pooled.bPooled = true;
        AStaticMeshActor* Mover = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"), FVector(1.0f), FVector::ZeroVector);
        if (!Mover || !Sensor->EnsureMemberMID(Pooled, Mover, PooledMID, SunDirToward, false))
        {
            AddError(TEXT("the member was not minted"));
            return Out;
        }
        const FThermalLevelKey Key = RS::Thermal::MakeMemberKey(Pooled.Key, Mover);

        // The stale latch: the level re-created by a pin, a solve (its ground seed held in the NaN
        // world), the pin released.
        Subsys->RemoveLevel(Key);
        Subsys->PinLevel(Key, 77.0f);
        Subsys->SolveSteadyState(/*MaxIterations*/ 50, /*ToleranceC*/ 0.01f, /*InternalStep_s*/ 60.0f);
        if (bNaNHour && !TestTrue(TEXT("precondition: the solve left the deep latch set"),
                                  Subsys->GetLevel(Key) && Subsys->GetLevel(Key)->bDeepHoldingNonFinite))
        {
            return Out;
        }
        Subsys->ReleaseLevel(Key);

        // The next capture: the member takes its type's material and probe.
        Sensor->EnsureMemberMID(Pooled, Mover, PooledMID, SunDirToward, false);
        const FThermalLevel* L = Subsys->GetLevel(Key);
        if (L) { Out.bOk = true; Out.T_C = L->T_C; Out.Last = L->LastThermalSeconds; }
        Subsys->SetTimeSource(nullptr);
        return Out;
    };

    const FRun Healthy = Run(false);
    // The NaN world's held ground seeds, one Error per episode (the member key prints the pooled key's
    // name): the pooled level's; the member's first; the pin-created level's, in the solve; and the new
    // material's, a new episode.
    AddExpectedMessagePlain(TEXT("T_deep_C is not finite (bad input: DeltaSolarC)"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 4);
    const FRun Held = Run(true);
    if (!TestTrue(TEXT("both worlds ran"), Healthy.bOk && Held.bOk)) { return false; }
    TestTrue(FString::Printf(TEXT("precondition: the healthy world's member is seeded off the pin (%.6f)"), Healthy.T_C),
             Healthy.Last >= 0.0 && Healthy.T_C != 77.0f);
    TestTrue(FString::Printf(TEXT("the stale-latched member is seeded, not left at the pin (%.6f, last %.3f)"), Held.T_C, Held.Last),
             Held.Last >= 0.0 && Held.T_C != 77.0f);
    TestTrue(FString::Printf(TEXT("...exactly as in the healthy world (%.9g vs %.9g)"), Held.T_C, Healthy.T_C),
             FMemory::Memcmp(&Held.T_C, &Healthy.T_C, sizeof(float)) == 0);
    return true;
}

// A GROUND-COUPLED member whose material changes gets a new episode (review fix, 2026-11-01): its first
// material's ground seed is held (NaN-hour arc), which holds it whole with the deep latch set. A move with a
// new material re-arms the cold start; the latches are cleared, so the sensor requests it and the seed is
// retried (held again: a second Error, the new episode's). Before, the stale latch made the sensor skip it.
// RED (2026-11-01, 16bed306): no cold start was requested on the material change (the line logged 0 times).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSolarShapeGroundMemberMaterialChangeTest,
    "RealisticSensors.Thermal.SolarShape.GroundMemberMaterialChange",
    TestFlags)
bool FRSThermalSolarShapeGroundMemberMaterialChangeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys) { AddError(TEXT("UThermalWorldSubsystem not present.")); return false; }
    // One Error per episode: the pooled level's held ground, the member's first, and the new material's
    // (a new episode). Registered first: the pooled level seeds as it is minted.
    AddExpectedMessagePlain(TEXT("T_deep_C is not finite (bad input: DeltaSolarC)"), ELogVerbosity::Error,
        EAutomationExpectedMessageFlags::Contains, 3);
    Subsys->SetTimeSource(MakeShared<FSolarShapeArcOwner>());
    const FVector SunDirToward(0.0, 0.0, 1.0);
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial) { AddError(TEXT("no ThermalPassMaterial")); return false; }
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    FMaterialThermal Mat = MakeMat(0.8f);
    UMaterialInstanceDynamic* PooledMID = Sensor->GetOrCreateInlineMID(Mat);
    if (!PooledMID) { AddError(TEXT("GetOrCreateInlineMID minted nothing")); return false; }
    FThermalPooledSlot Pooled;
    Pooled.Key = RS::Thermal::MakeInlineKey(Mat.LevelHash());
    Pooled.Mat = Mat;
    Pooled.Mat.GroundThermalInertia_tiu = 1000.0f;   // the member reads its ground
    Pooled.bPooled = true;

    AStaticMeshActor* Mover = SpawnMesh(Fx.World, TEXT("/Engine/BasicShapes/Sphere.Sphere"), FVector(1.0f), FVector::ZeroVector);
    if (!Mover || !Sensor->EnsureMemberMID(Pooled, Mover, PooledMID, SunDirToward, false))
    {
        AddError(TEXT("the member was not minted"));
        return false;
    }
    const FThermalLevelKey Key = RS::Thermal::MakeMemberKey(Pooled.Key, Mover);
    {
        const FThermalLevel* L = Subsys->GetLevel(Key);
        if (!TestTrue(TEXT("precondition: the ground-coupled member is held whole, its deep latch set, its cold start kept"),
                      L && L->bDeepHoldingNonFinite && L->LastThermalSeconds < 0.0))
        {
            return false;
        }
    }

    RealisticSensorsTests::FTextCapture ColdStart(TEXT("cold-started at its equilibrium"));
    Pooled.Mat.GroundThermalInertia_tiu = 1200.0f;   // a new material
    Mover->SetActorLocation(FVector(500.0, 0.0, 0.0));
    Sensor->EnsureMemberMID(Pooled, Mover, PooledMID, SunDirToward, false);
    TestEqual(TEXT("the material change requests the cold start it is owed"), ColdStart.Num(), 1);
    const FThermalLevel* L = Subsys->GetLevel(Key);
    TestTrue(TEXT("...the retried seed is held again (a new episode: its latch set anew), cold start kept"),
             L && L->bDeepHoldingNonFinite && L->LastThermalSeconds < 0.0 && L->Mat.GroundThermalInertia_tiu == 1200.0f);

    // A move with no material change: held, and not re-requested.
    Mover->SetActorLocation(FVector(1000.0, 0.0, 0.0));
    Sensor->EnsureMemberMID(Pooled, Mover, PooledMID, SunDirToward, false);
    TestEqual(TEXT("a later move of the still-held member requests nothing"), ColdStart.Num(), 1);
    Subsys->SetTimeSource(nullptr);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
