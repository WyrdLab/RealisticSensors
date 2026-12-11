// RsSunDriverTests.cpp — URsSunDriverComponent: the day arc, the elevation-factor
// round trip, the disabled switch, and the missing-source Error;
// plus the editor preview hour, the BeginPlay clock seed and its one-seeder fence
// (owner's ask, brief 2026-09-09-sun-driver-preview-hour.md).
//
// The arc's numbers are the ANCHOR, not a convenience: elev(h) = 70*sin(pi*(h-6)/12)
// reproduces BP_ThermalSun's measured light pitches (2026-08-26) and the S07 engine log
// (sin(elev) 0.9397 at 12:00, 0.8714 at 14:00). The elevation-factor assertion is the
// one that matters most: it recomputes RS's own sin(elev) = (-forward).Z from the SAME
// actor the driver just aimed, so the cos-for-sin error (a control actor
// whose rotation is not the light's) cannot come back unnoticed.
//
// RED CHECKS — every assertion here has been SHOWN to fail, by rebuilding with a
// deliberate defect and re-running. Dates 2026-09-08, RS 3847637 + the review fixes:
//
//   A1  ApplyHour writes the ACTOR rotation (3847637's own code) instead of the driven
//       components' world rotations  -> BlueprintShapedRig RED at every hour, on all
//       three towardSun axes, the light's pitch/yaw, and "actor root untouched"
//       (h=2 towardSun read (-0.706, 0.538, 0.461) against the arc's (-0.245, 0.425,
//       -0.871); the angle error was a flat 90.0000 deg). Arc stayed green, because on
//       a light-is-root rig the actor rotation and the light rotation are the same
//       thing — which is exactly why the BP-shaped rig had to exist.
//   A2  the missing-source UE_LOG Error downgraded to Verbose -> MissingSourceErrors
//       RED: "Expected suppressed ('Warning') level log message or higher matching
//       'no directional UThermalObjectComponent is registered' did not occur"
//       (AddExpectedError with Occurrences == 0 fails on ZERO matches, per
//       AutomationTest.h:1849 — "must be seen one or more times ... or the test fails").
//   B   GetSolarElevationFactor reading `.X` instead of `.Z` — the
//       cos-for-sin error itself -> Arc RED at h=2/10/14 (h=10 expected 0.859487, got
//       0.000000), and it took InputsRpc.ComponentMatchesResolver down with it.
//       NOTE: the review's proposed mutation for this assertion — giving the rig's
//       source a relative pitch — is INERT and was measured green: the driver now
//       writes the SOURCE's world rotation directly, so any relative offset on it is
//       overwritten before the assertion runs. That is the world-rotation write working, not a gap.
//   C   the `bEnabled` guards removed from ApplyHour and BindToThermalClock ->
//       DisabledIsInert RED (light pitch -60.62 where -33.00 was authored, yaw 120.0
//       where 77.0 was). Deleting the guards rather than inverting them keeps the
//       failure attributable to this one test: the enabled-driver tests stay on their
//       normal path and remain green.
//
//   D   the parents-first sort removed from CollectDrivenComponents -> NestedRig RED at
//       every hour (h=2 child light read P=-62.85 Y=152.51 against the arc's P=60.62
//       Y=-60.00): the child was aimed against its parent's OLD rotation and then dragged.
//       The post-loop verification is the other half — it is what would catch a future
//       ordering regression, and it must stay AFTER the whole pass, since a mid-loop
//       check on a child an ancestor has yet to move reads a rotation that is not final.
//   E   Mobility: RsSunDriver.StationaryLightIsRefused carries two AddExpectedError
//       entries with Occurrences == 0, so it goes red if either the bind-time mobility
//       Error or the refused-move Error stops being emitted. It was seen red for real
//       during development: an earlier draft aimed the fixture AFTER registration, the
//       Stationary light refused that too, and the test reported the light at (0,0,0)
//       instead of its authored (-11, 22) — which is exactly the silent failure the
//       Errors exist to make loud.
//
//   F   EditorPreviewHour / SeedsClockAtBeginPlay / TwoSeedersRefused / GameWorldIgnoresPreview
//       (the 2026-09-09 preview-hour + seed pair). TWO mutated builds, not one, because
//       the two mutations that reach the editor-tick branch cancel each other out —
//       dropping the game-world guard while the preview test is negated sends a game
//       world down the subsystem path, which is what the test asserts anyway.
//         build 1 (measured 2026-09-09) — TickComponent's preview test NEGATED
//           (`if (!bPreviewInEditor)`) AND SeedThermalClockFromPreviewHour's flag test
//           inverted (early-return when the flag IS set):
//             EditorPreviewHour RED both halves — preview ON read light pitch -70.0000
//               against the 14:00 arc's -60.6218 (yaw 90.0000 vs 120.0000, towardSun
//               15.3871 deg off); preview OFF read -60.6218 against the 12:00 arc's
//               -70.0000, i.e. the two branches swapped exactly as the negation says.
//             SeedsClockAtBeginPlay RED both halves — flag ON left the clock at
//               12.000000 where 9.000000 was expected (light held the 12:00 arc,
//               towardSun 29.3555 deg off); flag OFF moved it to 9.000000 where
//               12.000000 was expected.
//             TwoSeedersRefused RED — "the first seeder owns the clock" read 12.000000
//               not 9.000000, ClockSeededBy stayed null, and the owner's re-seed to
//               16.000000 never landed.
//           GameWorldIgnoresPreview stayed GREEN under both mutations, correctly: its
//           world IS a game world, so the tick's IsGameWorld early-return fires first.
//         build 2 (measured 2026-09-09) — `|| World->IsGameWorld()` removed from
//           TickComponent's guard, mutation 1 restored:
//             GameWorldIgnoresPreview RED and NOTHING ELSE — the light took
//               PreviewHour = 3.0's arc (pitch 49.4975, yaw -45.0000, towardSun 166.0139
//               deg off) while the clock read 14.0. That guard is the ONLY thing standing
//               between bPreviewInEditor and a sun that disagrees with every level in the
//               scene, and this is the test that holds it.
//       NOTE on the AddExpectedError in TwoSeedersRefused: under build 1 the Error was
//       never emitted, and the unmatched expectation produced NO "did not occur" entry of
//       its own — unlike A2 above, where it was the only assertion in the test. The value
//       assertions are what carried that red; do not rely on the expectation alone.
//       Both mutations restored; the recorded green run is the restored build.
//
//   G   SeedRefusedAfterRuntimeWrite / SeedColdStartsExistingLevels, and the flipped
//       owner-idempotence assertion in TwoSeedersRefused (fix round, 2026-09-09). ONE
//       mutated build carrying both defects — they do not interact:
//         (i)  the `bClockWrittenAtRuntime` test deleted from TryClaimClockSeed ->
//              SeedRefusedAfterRuntimeWrite RED (the late rig dragged the clock to
//              9.000000 where 14.000000 had to stand, left a claim behind, and its sun
//              read 41.8360 deg off the clock's 14:00 arc) and TwoSeedersRefused RED
//              ("the claim's owner may NOT seed again" read 16.000000, not 9.000000 —
//              i.e. the pre-fix behaviour this assertion was flipped away from).
//         (ii) the seed's `ColdStartLevels()` call replaced by 0 ->
//              SeedColdStartsExistingLevels RED on all three of its comparisons: the
//              pre-existing level sat at 15.615 before and after the seed, where the
//              control world's set_time_of_day + cold start reached 2.8929.
//       Not red under (ii): SeedRefusedAfterRuntimeWrite's "the level seeded at the
//       harness's hour still holds that hour's T_eq" — with no cold start in the seed
//       there is nothing to disturb it. It is (i)'s assertions that carry that test.
//       ON AddExpectedError, corrected in fix round 2 after reading the engine rather than
//       inferring from these runs. An earlier version of this header claimed an unmatched
//       expectation "produces no 'did not occur' entry". That was a WRONG generalisation
//       from three reds that all happened to share one property. The engine
//       (UE 5.8.1 AutomationTest.cpp): `AddExpectedError` records the expectation at
//       verbosity WARNING — "as it's inclusive, and so checks for both Warnings and
//       Errors" (:1971-1975), so a UE_LOG Warning IS matched; and `HasMetExpectedMessages`
//       (:1808-1866) DOES add an Error event "Expected suppressed ('Warning') level log
//       message or higher matching '<pattern>' did not occur." for an Occurrences == 0
//       expectation that never fired. The reason it was never seen here is line 1376:
//           bTestSuccessful = bTestSuccessful && !CurrentTest->HasAnyErrors()
//                             && CurrentTest->HasMetExpectedMessages();
//       C++ SHORT-CIRCUITS. Every red measured in this file had already failed a value
//       assertion, so HasAnyErrors() was true and HasMetExpectedMessages() was never
//       CALLED — neither its Error nor its Info event exists in those logs. Measured
//       2026-09-09 on a mutation where the disabled-driver Warning genuinely
//       does not fire: green run 9 "Suppressed expected ... 1 times." Info lines including
//       'seed flag ignored: driver disabled'; red run 8 — that one simply absent, with no
//       "did not occur" in its place, and 0 occurrences of the log text itself.
//       PRACTICAL RULE: an expectation is a real check — on a build where nothing else in
//       that test fails, a log line that stops being emitted turns it red. It is only
//       invisible in a test that is already red, so never read "no did not occur entry" as
//       "the message fired".
//
//   H   DisabledIsInert's disabled-seed block and SeedColdStartsExistingLevels' world C
//       (fix round 2, 2026-09-09). ONE mutated build, two independent defects:
//         (A) the `!bEnabled` guard deleted from SeedThermalClockFromPreviewHour ->
//             DisabledIsInert RED: the clock read 3.000000 where the authored 12.000000
//             had to stand, bClockWrittenAtRuntime came back true, and a claim was
//             recorded. THIS IS THE POINT OF THE MOVE: the block used to sit AFTER the
//             test's own SetTimeOfDayHours(14), so bClockWrittenAtRuntime was already
//             true and RefusedAlreadyWritten refused the seed for the wrong reason — the
//             same mutation left the old block GREEN. A guard is only tested where no
//             other guard can stand in for it.
//         (B) the seed's cold start made unconditional again ->
//             SeedColdStartsExistingLevels RED on world C: the level moved 15.615425 ->
//             15.967033 on a seed to the hour it was ALREADY at. That drift is the
//             non-idempotence itself, and it is why "changing nothing must move nothing"
//             needs a test rather than an argument.
//       Both restored; the recorded green run is the restored build.
//
//   I   The severity split and the world's [NoSun] fence (owner's decision, 2026-09-09).
//       ONE mutated build, three independent log statements deleted, one per expectation:
//         (i)   the subsystem's [NoSun] UE_LOG -> NoDirectionalSourceWarnsOnce RED:
//               "Expected ('Warning') level log message or higher matching
//               '\[NoSun\] no directional thermal source registered' to occur 1 times with
//               Contains match type, but it was found 0 time(s)."
//         (ii)  the driver's wrong-actor UE_LOG(Error) -> ForeignSourceErrors RED:
//               "Expected suppressed ('Warning') level log message or higher matching
//               'lives on a DIFFERENT' did not occur."
//         (iii) the driver's missing-source UE_LOG(Warning) -> MissingSourceWarns RED,
//               same form, on the escaped '\[SunDriver\] ... no directional
//               UThermalObjectComponent is registered' pattern.
//       Each of those three tests failed on the EXPECTATION ALONE — no value assertion of
//       theirs broke — which is the clean confirmation of note G above: with nothing else
//       failing, HasMetExpectedMessages() is reached and does report the unmet expectation.
//       Two further things this build settled:
//         - The exact-count form (Occurrences == 1) is what pins the [NoSun] LATCH. Note
//           that a MET exact-count expectation logs nothing at all (the engine's Info
//           "Suppressed expected ..." line exists only for the Occurrences == 0 form), so
//           its silence in a green log is success, not absence.
//         - AddExpectedError patterns are REGEX by default, so the grep prefixes must be
//           written '\[NoSun\]' / '\[SunDriver\]' — unescaped they are character classes
//           and would match a single letter, asserting nothing.
//       All three restored; the recorded green run is the restored build.
//
// The arc's own shape was red-checked in the first round: negating ElevationDegAtHour
// turned Arc red on the pitch and forward-vector assertions at h=2/10/14 (h=6 is
// elevation 0, where a sign cannot show, and yaw is independent of it).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Components/DirectionalLightComponent.h"
#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/ThermalLevelRegistry.h"   // the seed's cold start is asserted on real levels

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The hours the arc is checked at: night (2), the sunrise crossing (6), and two
     *  daylight hours either side of noon (10, 14 — 14:00 is the stages' capture hour). */
    const TArray<float> ArcHours = { 2.0f, 6.0f, 10.0f, 14.0f };

    UThermalWorldSubsystem* GetThermalSubsystemOrFail(FAutomationTestBase& Test, UWorld* World)
    {
        if (!World)
        {
            Test.AddError(TEXT("Test fixture provided no UWorld."));
            return nullptr;
        }
        UThermalWorldSubsystem* Subsystem = World->GetSubsystem<UThermalWorldSubsystem>();
        if (!Subsystem)
        {
            Test.AddError(TEXT("UThermalWorldSubsystem not present on the transient test world."));
        }
        return Subsystem;
    }

    /** A Type-scope level key — the cheapest real level to park in the registry. */
    FThermalLevelKey TypeKey(const TCHAR* Name)
    {
        FThermalLevelKey K;
        K.Scope = EThermalLevelScope::Type;
        K.Name  = FName(Name);
        return K;
    }

    /** RAII transient EDITOR world. The one property under test is `!IsGameWorld()`:
     *  FControllerFixture's world is EWorldType::Game (and its InitializeActorsForPlay is
     *  what makes StationaryLightIsRefused's mobility refusal real), so the driver's
     *  editor-preview branch is unreachable through it. Kept local to this file rather
     *  than added to TestWorldHelpers.h — no other test needs a non-game world today. */
    struct FEditorWorldFixture
    {
        UWorld* World = nullptr;
        FWorldContext* WorldContext = nullptr;

        FEditorWorldFixture()
        {
            WorldContext = &GEngine->CreateNewWorldContext(EWorldType::Editor);
            World = UWorld::CreateWorld(EWorldType::Editor, /*bInformEngineOfWorld*/ false);
            WorldContext->SetCurrentWorld(World);
            // NOTE: deliberately NO InitializeActorsForPlay — that is the game-world path.
            // A world that had taken it would still report IsGameWorld() false, but it
            // would no longer stand for the editor this branch is about.
        }

        ~FEditorWorldFixture()
        {
            if (World)
            {
                World->BeginTearingDown();
                World->DestroyWorld(false);
            }
            if (WorldContext)
            {
                GEngine->DestroyWorldContext(World);
            }
            RealisticSensorsTests::FreeDestroyedTestWorlds();
        }
    };

    /** How the rig is shaped under the actor. Both must behave identically — the driver
     *  writes the driven components' WORLD rotations, so the hierarchy is not its business. */
    enum class ERigShape : uint8
    {
        LightIsRoot,        // an ADirectionalLight-style rig: the light IS the actor root
        BlueprintChildren,  // a BP_ThermalSun-style rig: identity root, children at (P=-70 Y=90)
        SourceRootLightChild // the source IS the root and the LIGHT hangs off it, off-axis
    };

    struct FSunRig
    {
        AActor*                      Actor  = nullptr;
        USceneComponent*             Root   = nullptr;
        UDirectionalLightComponent*  Light  = nullptr;
        UThermalObjectComponent*     Source = nullptr;
        URsSunDriverComponent*       Driver = nullptr;
    };

    /** The BP-shaped rig's child offset. Measured on S07 2026-09-08: BP_ThermalSun's
     *  ACTOR rotation is identity at every hour while its light + directional thermal
     *  component carry this relative rotation, which the Blueprint animates. */
    const FRotator BpChildRelativeRotation(-70.0f, 90.0f, 0.0f);

    FSunRig MakeSunRig(UWorld* World,
                       ERigShape Shape = ERigShape::LightIsRoot,
                       bool bWithDirectionalSource = true,
                       EComponentMobility::Type LightMobility = EComponentMobility::Movable,
                       const FRotator& AuthoredLightRotation = FRotator::ZeroRotator)
    {
        FSunRig Rig;
        Rig.Actor = World->SpawnActor<AActor>();
        check(Rig.Actor);

        if (Shape == ERigShape::SourceRootLightChild)
        {
            // The SOURCE is the root here, so it is built first and the light hangs off it.
            check(bWithDirectionalSource);
            Rig.Source = NewObject<UThermalObjectComponent>(Rig.Actor);
            Rig.Source->Shape = EThermalSourceShape::Directional;
            Rig.Source->Mobility = EComponentMobility::Movable;
            Rig.Actor->SetRootComponent(Rig.Source);
            Rig.Root = Rig.Source;
            Rig.Actor->AddInstanceComponent(Rig.Source);
            Rig.Source->RegisterComponent();

            Rig.Light = NewObject<UDirectionalLightComponent>(Rig.Actor);
            Rig.Light->Mobility = LightMobility;
            Rig.Light->SetupAttachment(Rig.Source);
            Rig.Light->SetRelativeRotation(BpChildRelativeRotation);   // deliberately off-axis
            Rig.Light->RegisterComponent();

            Rig.Driver = NewObject<URsSunDriverComponent>(Rig.Actor);
            Rig.Actor->AddInstanceComponent(Rig.Driver);
            Rig.Driver->RegisterComponent();
            return Rig;
        }

        if (Shape == ERigShape::BlueprintChildren)
        {
            Rig.Root = NewObject<USceneComponent>(Rig.Actor);
            Rig.Actor->SetRootComponent(Rig.Root);
            Rig.Root->RegisterComponent();
        }

        Rig.Light = NewObject<UDirectionalLightComponent>(Rig.Actor);
        // Movable unless a test asks otherwise: a non-Movable driven component is REFUSED a
        // move in a game world (this fixture's world is EWorldType::Game, initialized, with
        // initialized actors — CheckStaticMobilityAndWarn's full predicate) and the driver
        // Errors on it. RsSunDriver.StationaryLightIsRefused is the test that proves it.
        Rig.Light->Mobility = LightMobility;
        if (Shape == ERigShape::BlueprintChildren)
        {
            Rig.Light->SetupAttachment(Rig.Root);
            Rig.Light->SetRelativeRotation(BpChildRelativeRotation);
        }
        else
        {
            Rig.Actor->SetRootComponent(Rig.Light);
            Rig.Root = Rig.Light;
            // The "saved" aim, applied BEFORE registration — which is the only moment a
            // Stationary component can be aimed at all (CheckStaticMobilityAndWarn's
            // predicate requires IsRegistered()). This is how a placed map actor gets its
            // authored rotation, so the fixture matches the real case it stands for.
            if (!AuthoredLightRotation.IsNearlyZero())
            {
                Rig.Light->SetRelativeRotation(AuthoredLightRotation);
            }
        }
        Rig.Light->RegisterComponent();

        if (bWithDirectionalSource)
        {
            Rig.Source = NewObject<UThermalObjectComponent>(Rig.Actor);
            Rig.Source->Shape = EThermalSourceShape::Directional;
            Rig.Source->Mobility = EComponentMobility::Movable;
            Rig.Source->SetupAttachment(                       // attach BEFORE registering
                Shape == ERigShape::BlueprintChildren ? Rig.Root : Rig.Light);
            if (Shape == ERigShape::BlueprintChildren)
            {
                Rig.Source->SetRelativeRotation(BpChildRelativeRotation);
            }
            Rig.Actor->AddInstanceComponent(Rig.Source);
            Rig.Source->RegisterComponent();
        }

        Rig.Driver = NewObject<URsSunDriverComponent>(Rig.Actor);
        Rig.Actor->AddInstanceComponent(Rig.Driver);
        Rig.Driver->RegisterComponent();
        return Rig;
    }

    /** The arc's expected WORLD rotation at `H` for the tests' parameters, recomputed here
     *  rather than read back from the component under test. */
    FRotator ExpectedRotation(float H, float YawAtNoon)
    {
        return FRotator(-70.0f * FMath::Sin(PI * (H - 6.0f) / 12.0f),
                        YawAtNoon + 15.0f * (H - 12.0f),
                        0.0f);
    }

    /** Assert the vector RS actually reads — the directional component's
     *  GetEffectiveDirectionOrPosition — against the arc, per axis and as an angle. */
    void CheckSourceVectorFollowsArc(FAutomationTestBase& Test, const FSunRig& Rig,
                                     float H, float YawAtNoon, const TCHAR* RigName)
    {
        const FVector Expected = -ExpectedRotation(H, YawAtNoon).Vector();   // unit TOWARD the sun
        const FVector Actual   = Rig.Source->GetEffectiveDirectionOrPosition().GetSafeNormal();

        // 0.1 deg of arc is 2*sin(0.05 deg) = 0.001745 of unit-vector separation.
        const float AxisTol = 0.002f;
        Test.TestTrue(FString::Printf(
            TEXT("%s h=%.1f: RS's towardSun X %.5f matches the arc's %.5f"), RigName, H, Actual.X, Expected.X),
            FMath::Abs(Actual.X - Expected.X) < AxisTol);
        Test.TestTrue(FString::Printf(
            TEXT("%s h=%.1f: RS's towardSun Y %.5f matches the arc's %.5f"), RigName, H, Actual.Y, Expected.Y),
            FMath::Abs(Actual.Y - Expected.Y) < AxisTol);
        Test.TestTrue(FString::Printf(
            TEXT("%s h=%.1f: RS's towardSun Z %.5f matches the arc's %.5f"), RigName, H, Actual.Z, Expected.Z),
            FMath::Abs(Actual.Z - Expected.Z) < AxisTol);

        const float AngleDeg = FMath::RadiansToDegrees(static_cast<float>(
            FMath::Acos(FMath::Clamp(FVector::DotProduct(Actual, Expected), -1.0, 1.0))));
        Test.TestTrue(FString::Printf(
            TEXT("%s h=%.1f: RS's towardSun is within 0.1 deg of the arc (got %.4f)"), RigName, H, AngleDeg),
            AngleDeg < 0.1f);
    }
}

// ----------------------------------------------------------------------------
// 1 — the arc, on a light-is-root rig: the DRIVEN components (not the actor) land on
//     elev(h) = Max*sin(pi*(h-Sunrise)/span) to 0.1 deg, the vector RS actually reads
//     follows it per axis, and GetSolarElevationFactor is that same vector's sin(elev)^k.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverArcTest,
    "RealisticSensors.Thermal.SunDriver.Arc",
    TestFlags)
bool FRSSunDriverArcTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
    const float YawAtNoon = 25.0f;   // a non-zero noon yaw, so a dropped term shows
    Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;
    Rig.Driver->BindToThermalClock();

    TestTrue(TEXT("the rig's directional component is the one RS resolves"),
             Subsys->FindDirectionalSource() == Rig.Source);

    for (float H : ArcHours)
    {
        Subsys->SetTimeOfDayHours(H);
        const FRotator Expected = ExpectedRotation(H, YawAtNoon);

        // The LIGHT (what renders) and the SOURCE (what RS reads) are both driven, and
        // must agree — a rig where they diverge is the cos-for-sin error by another route.
        const FRotator LightRot = Rig.Light->GetComponentRotation();
        TestTrue(FString::Printf(TEXT("h=%.1f light pitch %.4f matches the arc's %.4f to 0.1 deg"),
                                 H, LightRot.Pitch, Expected.Pitch),
                 FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Pitch, Expected.Pitch)) < 0.1f);
        TestTrue(FString::Printf(TEXT("h=%.1f light yaw %.4f matches the arc's %.4f to 0.1 deg"),
                                 H, LightRot.Yaw, Expected.Yaw),
                 FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Yaw, Expected.Yaw)) < 0.1f);

        // What RS ACTUALLY READS, per axis — not the actor's forward, not Z alone.
        CheckSourceVectorFollowsArc(*this, Rig, H, YawAtNoon, TEXT("light-is-root"));

        // RS's own reading of the SOURCE's vector: sin(elev) = (-forward).Z, clamped to
        // zero at or below the horizon, raised to SolarElevationExponent. This is the
        // assertion the cos-for-sin error would have to get past.
        const float SinElev = static_cast<float>(
            Rig.Source->GetEffectiveDirectionOrPosition().GetSafeNormal().Z);
        const float ExpectedFactor = (SinElev <= 0.0f)
            ? 0.0f
            : FMath::Clamp(FMath::Pow(SinElev, FMath::Max(Subsys->SolarElevationExponent, 0.1f)), 0.0f, 1.0f);
        TestEqual(FString::Printf(TEXT("h=%.1f GetSolarElevationFactor matches sin(elev)^k of the driven source vector"), H),
                  Subsys->GetSolarElevationFactor(), ExpectedFactor, 1e-4f);
    }

    // NOTE: no "root untouched" assertion here — on this rig the light IS the actor
    // root, so driving the light necessarily moves the root. The root-untouched
    // property is what the BP-shaped rig below tests, where the root is a separate
    // identity component.

    Rig.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 1b — the SAME arc on a BP_ThermalSun-shaped rig: identity actor root, light and
//      directional source as CHILDREN carrying a non-identity relative rotation
//      (P=-70 Y=90, measured on S07). The driver writes world rotations, so the
//      hierarchy must not matter. This is the test that fails on 3847637, whose
//      ApplyHour wrote the ACTOR rotation and so COMPOSED with the child offset.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverBlueprintShapedRigTest,
    "RealisticSensors.Thermal.SunDriver.BlueprintShapedRig",
    TestFlags)
bool FRSSunDriverBlueprintShapedRigTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::BlueprintChildren);
    const float YawAtNoon = 90.0f;   // the shipped default — S07's measured noon yaw
    Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;

    TestTrue(TEXT("the fixture really is BP-shaped: the children start off-axis"),
             Rig.Source->GetComponentRotation().Equals(BpChildRelativeRotation, 0.01f));

    Rig.Driver->BindToThermalClock();

    for (float H : ArcHours)
    {
        Subsys->SetTimeOfDayHours(H);
        const FRotator Expected = ExpectedRotation(H, YawAtNoon);

        CheckSourceVectorFollowsArc(*this, Rig, H, YawAtNoon, TEXT("bp-shaped"));

        const FRotator LightRot = Rig.Light->GetComponentRotation();
        TestTrue(FString::Printf(TEXT("bp-shaped h=%.1f light pitch %.4f matches the arc's %.4f"),
                                 H, LightRot.Pitch, Expected.Pitch),
                 FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Pitch, Expected.Pitch)) < 0.1f);
        TestTrue(FString::Printf(TEXT("bp-shaped h=%.1f light yaw %.4f matches the arc's %.4f"),
                                 H, LightRot.Yaw, Expected.Yaw),
                 FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Yaw, Expected.Yaw)) < 0.1f);

        // The actor root stays identity at every hour — the driver never writes it, so a
        // Detach hands the rig back exactly as the Blueprint left it.
        TestTrue(FString::Printf(TEXT("bp-shaped h=%.1f actor root untouched"), H),
                 Rig.Actor->GetActorRotation().IsNearlyZero(0.01f));
    }

    Rig.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 1c — a driven LIGHT attached UNDER a driven SOURCE. Setting a world rotation on a
//      parent DRAGS its children, so aiming the child first leaves it composed against
//      the parent's OLD rotation. CollectDrivenComponents sorts parents-first and
//      ApplyHour verifies after the whole pass; this is the rig that proves both.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverNestedRigTest,
    "RealisticSensors.Thermal.SunDriver.NestedRig",
    TestFlags)
bool FRSSunDriverNestedRigTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::SourceRootLightChild);
    const float YawAtNoon = 90.0f;
    Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;

    TestTrue(TEXT("the fixture really is nested: the light hangs off the source, off-axis"),
             Rig.Light->GetAttachParent() == Rig.Source);

    Rig.Driver->BindToThermalClock();

    for (float H : ArcHours)
    {
        Subsys->SetTimeOfDayHours(H);
        const FRotator Expected = ExpectedRotation(H, YawAtNoon);

        // The CHILD is the one an unsorted pass gets wrong.
        const FRotator LightRot = Rig.Light->GetComponentRotation();
        TestTrue(FString::Printf(TEXT("nested h=%.1f child light pitch %.4f matches the arc's %.4f"),
                                 H, LightRot.Pitch, Expected.Pitch),
                 FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Pitch, Expected.Pitch)) < 0.1f);
        TestTrue(FString::Printf(TEXT("nested h=%.1f child light yaw %.4f matches the arc's %.4f"),
                                 H, LightRot.Yaw, Expected.Yaw),
                 FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Yaw, Expected.Yaw)) < 0.1f);

        CheckSourceVectorFollowsArc(*this, Rig, H, YawAtNoon, TEXT("nested"));
    }

    Rig.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 1d — a STATIONARY driven light. USceneComponent::CheckStaticMobilityAndWarn refuses
//      the move (non-Movable + registered + game world + initialized world + initialized
//      owner — all true in this fixture) and SetWorldRotation DISCARDS that bool, so the
//      sun would silently hold the map's saved direction in PIE and in a cooked build
//      while the editor preview appeared to work. A placed ADirectionalLight defaults to
//      Stationary, which is exactly what a placed rig will carry the driver on. This is the one
//      Error path with no other way to be seen.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverStationaryLightIsRefusedTest,
    "RealisticSensors.Thermal.SunDriver.StationaryLightIsRefused",
    TestFlags)
bool FRSSunDriverStationaryLightIsRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    AddExpectedError(TEXT("has Mobility=1"),
                     EAutomationExpectedErrorFlags::Contains, 0);   // bind-time, per component
    AddExpectedError(TEXT("did not take"),
                     EAutomationExpectedErrorFlags::Contains, 0);   // the refused move itself

    const FRotator Authored(-11.0f, 22.0f, 0.0f);
    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot, /*bWithDirectionalSource*/ true,
                             EComponentMobility::Stationary, Authored);
    TestEqual(TEXT("the fixture starts at its authored pitch"),
              static_cast<float>(Rig.Light->GetComponentRotation().Pitch),
              static_cast<float>(Authored.Pitch), 0.05f);

    Rig.Driver->BindToThermalClock();   // Errors on the Stationary light, then aims
    Subsys->SetTimeOfDayHours(14.0f);

    TestEqual(TEXT("a Stationary light REFUSES the driver's rotation and holds its authored pitch"),
              static_cast<float>(Rig.Light->GetComponentRotation().Pitch),
              static_cast<float>(Authored.Pitch), 0.05f);
    TestEqual(TEXT("...and its authored yaw"),
              static_cast<float>(Rig.Light->GetComponentRotation().Yaw),
              static_cast<float>(Authored.Yaw), 0.05f);

    Rig.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 2 — bEnabled = false means the driver touches NOTHING on a clock set.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverDisabledIsInertTest,
    "RealisticSensors.Thermal.SunDriver.DisabledIsInert",
    TestFlags)
bool FRSSunDriverDisabledIsInertTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
    const FRotator Authored(-33.0f, 77.0f, 0.0f);
    Rig.Light->SetWorldRotation(Authored);
    Rig.Source->SetWorldRotation(Authored);

    Rig.Driver->bEnabled = false;
    Rig.Driver->BindToThermalClock();   // must not bind while disabled

    // The world's CLOCK is one of the things a disabled driver must not touch — and this
    // block has to run BEFORE the SetTimeOfDayHours below. Fix round 2: it used to
    // sit after that write, which set bClockWrittenAtRuntime, so deleting the `!bEnabled`
    // guard from SeedThermalClockFromPreviewHour still passed — RefusedAlreadyWritten
    // refused the seed for the WRONG reason and the check could not tell the two apart.
    // Here the clock is untouched (12.0, flag false), so only the bEnabled guard can
    // produce this outcome, and both assertions below say which state they are pinning.
    AddExpectedError(TEXT("seed flag ignored: driver disabled"),
                     EAutomationExpectedErrorFlags::Contains, 0);
    Rig.Driver->bSeedThermalClockAtBeginPlay = true;
    Rig.Driver->PreviewHour = 3.0f;
    Rig.Driver->SeedThermalClockFromPreviewHour();
    TestEqual(TEXT("a disabled driver does not seed the clock — it holds the authored 12.0"),
              Subsys->GetTimeOfDayHours(), 12.0f, 1e-4f);
    TestFalse(TEXT("...and the clock is still UNWRITTEN at runtime, so nothing else could have refused the seed"),
              Subsys->bClockWrittenAtRuntime);
    TestTrue(TEXT("...and no seed claim was recorded"), Subsys->ClockSeededBy.Get() == nullptr);
    Rig.Driver->bSeedThermalClockAtBeginPlay = false;   // the rest of this test is about aiming

    Subsys->SetTimeOfDayHours(14.0f);
    const FRotator AfterLight  = Rig.Light->GetComponentRotation();
    const FRotator AfterSource = Rig.Source->GetComponentRotation();
    TestEqual(TEXT("disabled driver leaves the light's pitch alone"),
              static_cast<float>(AfterLight.Pitch), static_cast<float>(Authored.Pitch), 1e-3f);
    TestEqual(TEXT("disabled driver leaves the light's yaw alone"),
              static_cast<float>(AfterLight.Yaw),   static_cast<float>(Authored.Yaw),   1e-3f);
    TestEqual(TEXT("disabled driver leaves the source's pitch alone"),
              static_cast<float>(AfterSource.Pitch), static_cast<float>(Authored.Pitch), 1e-3f);

    // ...and re-enabling + binding takes over from the same call, not a tick later.
    Rig.Driver->bEnabled = true;
    Rig.Driver->BindToThermalClock();
    TestTrue(TEXT("binding aims the rig immediately (no one-tick stale-sun window)"),
             FMath::Abs(FMath::FindDeltaAngleDegrees(Rig.Source->GetComponentRotation().Pitch,
                                                     -Rig.Driver->ElevationDegAtHour(14.0f))) < 0.1f);

    Rig.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 3 — the two missing/misplaced-source cases, which are NOT the same severity
//     (owner's decision 2026-09-09):
//       no directional component anywhere -> WARNING. A light-only rig is legitimate (an
//         RGB-only scene, a visual preview); the driver keeps aiming the lights. Whether
//         that MATTERS is a world question, and UThermalWorldSubsystem's [NoSun] Warning
//         is what answers it — see SunNoDirectionalSourceWarnsOnce below.
//       the component on a DIFFERENT actor -> ERROR, unchanged. That is the attach
//         trap: RS reads THAT transform, so the render moves and the solve does not.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverMissingSourceWarnsTest,
    "RealisticSensors.Thermal.SunDriver.MissingSourceWarns",
    TestFlags)
bool FRSSunDriverMissingSourceWarnsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // NOTE: AddExpectedError treats the pattern as a REGEX (IsRegex defaults true), so the
    // grep prefix's brackets must be escaped or `[SunDriver]` reads as a character class
    // and matches a single letter. Escaping it is deliberate — the prefix is part of what
    // this asserts, because the M1 gate and the stage logs grep on it.
    AddExpectedError(TEXT("\\[SunDriver\\] RsSunDriver on '.*': no directional UThermalObjectComponent is registered"),
                     EAutomationExpectedErrorFlags::Contains, 0);   // 0 = one or more

    FSunRig Bare = MakeSunRig(Fx.World, ERigShape::LightIsRoot, /*bWithDirectionalSource*/ false);
    TestNull(TEXT("no directional source is registered in this world"), Subsys->FindDirectionalSource());
    Bare.Driver->BindToThermalClock();

    // The driver still drives — this case is INFORMATION, not a fault, and a light-only
    // rig is a supported scene. (That the expectation above is satisfied is the assertion
    // that it is still reported at all: AddExpectedError records at verbosity Warning.)
    Subsys->SetTimeOfDayHours(14.0f);
    TestTrue(TEXT("the light is still aimed at the arc despite the missing source"),
             FMath::Abs(FMath::FindDeltaAngleDegrees(Bare.Light->GetComponentRotation().Pitch,
                                                     -Bare.Driver->ElevationDegAtHour(14.0f))) < 0.1f);
    TestEqual(TEXT("...and RS reports zero solar, because it has nothing to read"),
              Subsys->GetSolarElevationFactor(), 0.0f, 1e-6f);

    Bare.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 3b — the directional source lives on ANOTHER actor: still an ERROR. This is the case
//      the severity split must NOT have softened — the driver aims a rig RS is not
//      reading, so the render moves and the solve does not.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverForeignSourceErrorsTest,
    "RealisticSensors.Thermal.SunDriver.ForeignSourceErrors",
    TestFlags)
bool FRSSunDriverForeignSourceErrorsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // Occurrences 0 means "one or more", so this fails if the message stops being emitted.
    // Its ERROR-ness is what test 3 above no longer asserts and this one must.
    AddExpectedError(TEXT("lives on a DIFFERENT"),
                     EAutomationExpectedErrorFlags::Contains, 0);

    // The source-owning rig registers FIRST, so FindDirectionalSource resolves to it.
    FSunRig Owner = MakeSunRig(Fx.World, ERigShape::LightIsRoot, /*bWithDirectionalSource*/ true);
    TestTrue(TEXT("the first rig's component is the one RS resolves"),
             Subsys->FindDirectionalSource() == Owner.Source);

    // ...and the driver under test is on a DIFFERENT actor with no source of its own.
    FSunRig Foreign = MakeSunRig(Fx.World, ERigShape::LightIsRoot, /*bWithDirectionalSource*/ false);
    Foreign.Driver->BindToThermalClock();   // must Error, naming the other actor

    // It still drives its own light — the Error is about what RS reads, not about refusing.
    Subsys->SetTimeOfDayHours(14.0f);
    TestTrue(TEXT("the foreign-source driver still aims its own light"),
             FMath::Abs(FMath::FindDeltaAngleDegrees(Foreign.Light->GetComponentRotation().Pitch,
                                                     -Foreign.Driver->ElevationDegAtHour(14.0f))) < 0.1f);

    Foreign.Driver->UnbindFromThermalClock();
    Owner.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 3c — the WORLD's fence: a thermal scene that actually resolves a solar term with no
//      directional source registered gets ONE [NoSun] Warning, at the moment something
//      asks — not at world start, where a sunless world is just early. Re-armed when a
//      directional source registers, so a late sun is not reported forever.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunNoDirectionalSourceWarnsOnceTest,
    "RealisticSensors.Thermal.SunDriver.NoDirectionalSourceWarnsOnce",
    TestFlags)
bool FRSSunNoDirectionalSourceWarnsOnceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // EXACTLY once across two solves — the latch is half of what is under test, so an
    // occurrence count of 1 (not "one or more") is the assertion.
    AddExpectedError(TEXT("\\[NoSun\\] no directional thermal source registered"),
                     EAutomationExpectedErrorFlags::Contains, 1);

    // Thermal content with no sun anywhere: one ordinary (non-directional) component.
    AActor* Host = Fx.World->SpawnActor<AActor>();
    check(Host);
    UThermalObjectComponent* Body = NewObject<UThermalObjectComponent>(Host);
    Body->Shape = EThermalSourceShape::Point;    // NOT directional — this is content, not a sun
    Host->AddInstanceComponent(Body);
    Body->RegisterComponent();

    TestNull(TEXT("the world really has no directional source"), Subsys->FindDirectionalSource());

    // Two solves. The Warning fires on the first and the latch swallows the second.
    Subsys->SolveSteadyState();
    Subsys->SolveSteadyState();

    // A directional source arrives -> the fence re-arms, and nothing further is reported
    // because there is now a sun to read. If the re-arm were wrong in the other direction
    // (never re-arming), this would still pass — which is why the re-arm's own value is
    // stated at the code line rather than claimed here.
    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot, /*bWithDirectionalSource*/ true);
    TestTrue(TEXT("a directional source is now registered"),
             Subsys->FindDirectionalSource() == Rig.Source);

    // Bind, which aims the rig at the clock's noon. Without this the source sits at its
    // spawn rotation — pitch 0, i.e. the sun exactly ON the horizon — and
    // GetSolarElevationFactor correctly returns 0 for it. (Measured: this assertion went
    // red that way first. A registered source is not the same thing as a source that is
    // above the horizon, and the fence is about the former.)
    Rig.Driver->BindToThermalClock();

    Subsys->SolveSteadyState();
    TestTrue(TEXT("...and the solar factor is live again"),
             Subsys->GetSolarElevationFactor() > 0.0f);

    Rig.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 4 — the EDITOR PREVIEW hour (owner's ask, 2026-09-09). In a NON-game world the tick
//     applies PreviewHour when bPreviewInEditor is set, and the editor world's clock
//     when it is not (the shipped behaviour). Neither writes the clock: the preview
//     moves the LIGHT only, which is what keeps it from being a second writer.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverEditorPreviewHourTest,
    "RealisticSensors.Thermal.SunDriver.EditorPreviewHour",
    TestFlags)
bool FRSSunDriverEditorPreviewHourTest::RunTest(const FString& Parameters)
{
    FEditorWorldFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    TestFalse(TEXT("the preview fixture's world really is NOT a game world"), Fx.World->IsGameWorld());
    TestEqual(TEXT("the editor world's clock sits at the subsystem's authored hour"),
              Subsys->GetTimeOfDayHours(), 12.0f, 1e-4f);

    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
    const float YawAtNoon = 90.0f;
    Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;
    Rig.Driver->bPreviewInEditor = true;
    Rig.Driver->PreviewHour = 14.0f;   // deliberately NOT the clock's 12, so a fallthrough shows

    // NO BindToThermalClock here on purpose: the editor path IS the tick, and binding
    // would aim the rig from the clock and hide a preview branch that did nothing.
    Rig.Driver->TickComponent(1.0f / 60.0f, LEVELTICK_All, /*ThisTickFunction*/ nullptr);

    const FRotator At14 = ExpectedRotation(14.0f, YawAtNoon);
    const FRotator PreviewLight = Rig.Light->GetComponentRotation();
    TestTrue(FString::Printf(TEXT("preview ON: light pitch %.4f is the 14:00 arc's %.4f"),
                             PreviewLight.Pitch, At14.Pitch),
             FMath::Abs(FMath::FindDeltaAngleDegrees(PreviewLight.Pitch, At14.Pitch)) < 0.1f);
    TestTrue(FString::Printf(TEXT("preview ON: light yaw %.4f is the 14:00 arc's %.4f"),
                             PreviewLight.Yaw, At14.Yaw),
             FMath::Abs(FMath::FindDeltaAngleDegrees(PreviewLight.Yaw, At14.Yaw)) < 0.1f);
    CheckSourceVectorFollowsArc(*this, Rig, 14.0f, YawAtNoon, TEXT("editor-preview-on"));

    // The preview moves the light, NEVER the clock — that is what makes it safe to leave
    // on by default without becoming a second writer of the sun.
    TestEqual(TEXT("preview ON does not write the clock"), Subsys->GetTimeOfDayHours(), 12.0f, 1e-4f);

    // Preview OFF: back to the editor world's subsystem hour, exactly as it shipped.
    Rig.Driver->bPreviewInEditor = false;
    Rig.Driver->TickComponent(1.0f / 60.0f, LEVELTICK_All, /*ThisTickFunction*/ nullptr);

    const FRotator At12 = ExpectedRotation(12.0f, YawAtNoon);
    const FRotator ClockLight = Rig.Light->GetComponentRotation();
    TestTrue(FString::Printf(TEXT("preview OFF: light pitch %.4f is the clock's 12:00 arc %.4f"),
                             ClockLight.Pitch, At12.Pitch),
             FMath::Abs(FMath::FindDeltaAngleDegrees(ClockLight.Pitch, At12.Pitch)) < 0.1f);
    TestTrue(FString::Printf(TEXT("preview OFF: light yaw %.4f is the clock's 12:00 arc %.4f"),
                             ClockLight.Yaw, At12.Yaw),
             FMath::Abs(FMath::FindDeltaAngleDegrees(ClockLight.Yaw, At12.Yaw)) < 0.1f);
    CheckSourceVectorFollowsArc(*this, Rig, 12.0f, YawAtNoon, TEXT("editor-preview-off"));

    return true;
}

// ----------------------------------------------------------------------------
// 5 — bSeedThermalClockAtBeginPlay: the BeginPlay pair (bind, then seed) moves the CLOCK
//     to PreviewHour through the one writer, so the map plays from the previewed hour and
//     the sun follows because it always follows the clock. Flag off ⇒ nothing moves.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverSeedsClockAtBeginPlayTest,
    "RealisticSensors.Thermal.SunDriver.SeedsClockAtBeginPlay",
    TestFlags)
bool FRSSunDriverSeedsClockAtBeginPlayTest::RunTest(const FString& Parameters)
{
    const float YawAtNoon = 90.0f;

    // ---- flag ON ----------------------------------------------------------
    {
        RealisticSensorsTests::FControllerFixture Fx;   // a GAME world
        UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
        if (!Subsys) { return false; }

        TestEqual(TEXT("the clock starts at the subsystem's authored hour"),
                  Subsys->GetTimeOfDayHours(), 12.0f, 1e-4f);

        const float RateBefore = Subsys->TimeOfDayRate_hours_per_sec;

        FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
        Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;
        Rig.Driver->PreviewHour = 9.0f;
        Rig.Driver->bSeedThermalClockAtBeginPlay = true;

        // BeginPlay's pair, in BeginPlay's order. Both are public precisely because
        // AActor::BeginPlay never runs on this transient world.
        Rig.Driver->BindToThermalClock();
        Rig.Driver->SeedThermalClockFromPreviewHour();

        TestEqual(TEXT("the seed moved the clock to PreviewHour"),
                  Subsys->GetTimeOfDayHours(), 9.0f, 1e-4f);

        // ...and the light followed via OnTimeOfDayChanged — i.e. through the ONE writer,
        // not by the driver aiming itself at PreviewHour behind the clock's back.
        const FRotator At9 = ExpectedRotation(9.0f, YawAtNoon);
        const FRotator LightRot = Rig.Light->GetComponentRotation();
        TestTrue(FString::Printf(TEXT("seeded: light pitch %.4f is the 09:00 arc's %.4f"),
                                 LightRot.Pitch, At9.Pitch),
                 FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Pitch, At9.Pitch)) < 0.1f);
        TestTrue(FString::Printf(TEXT("seeded: light yaw %.4f is the 09:00 arc's %.4f"),
                                 LightRot.Yaw, At9.Yaw),
                 FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Yaw, At9.Yaw)) < 0.1f);
        CheckSourceVectorFollowsArc(*this, Rig, 9.0f, YawAtNoon, TEXT("seeded"));

        // The RATE is not the seed's business (a project may start every map frozen by config).
        TestEqual(TEXT("the seed leaves the clock RATE alone"),
                  Subsys->TimeOfDayRate_hours_per_sec, RateBefore, 1e-9f);

        Rig.Driver->UnbindFromThermalClock();
    }

    // ---- flag OFF: a fresh world, because the first one's clock has been claimed ----
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
        if (!Subsys) { return false; }

        FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
        Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;
        Rig.Driver->PreviewHour = 9.0f;
        Rig.Driver->bSeedThermalClockAtBeginPlay = false;   // the shipped default

        Rig.Driver->BindToThermalClock();
        Rig.Driver->SeedThermalClockFromPreviewHour();      // must early-return

        TestEqual(TEXT("flag OFF leaves the clock at the map's authored hour"),
                  Subsys->GetTimeOfDayHours(), 12.0f, 1e-4f);
        CheckSourceVectorFollowsArc(*this, Rig, 12.0f, YawAtNoon, TEXT("unseeded"));

        Rig.Driver->UnbindFromThermalClock();
    }

    return true;
}

// ----------------------------------------------------------------------------
// 6 — TWO seeders in one world: the first claims the clock, the second logs an Error
//     naming both actors and seeds nothing. Without the fence the surviving hour would be
//     actor-initialisation order — a silent choice between two plausible hours.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverTwoSeedersRefusedTest,
    "RealisticSensors.Thermal.SunDriver.TwoSeedersRefused",
    TestFlags)
bool FRSSunDriverTwoSeedersRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    AddExpectedError(TEXT("was already seeded by the driver on"),
                     EAutomationExpectedErrorFlags::Contains, 0);   // 0 = one or more
    // The owner's own re-seed at the end of this test takes the OTHER refusal — its first
    // seed wrote the clock. Expected explicitly rather than left to the runner's tolerance
    // for warnings: an unasserted log line is an untested one.
    AddExpectedError(TEXT("has already been written at runtime"),
                     EAutomationExpectedErrorFlags::Contains, 0);

    FSunRig First = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
    First.Driver->PreviewHour = 9.0f;
    First.Driver->bSeedThermalClockAtBeginPlay = true;
    First.Driver->BindToThermalClock();
    First.Driver->SeedThermalClockFromPreviewHour();
    TestEqual(TEXT("the first seeder owns the clock"), Subsys->GetTimeOfDayHours(), 9.0f, 1e-4f);
    TestTrue(TEXT("the subsystem recorded WHICH component seeded it"),
             Subsys->ClockSeededBy.Get() == First.Driver);

    // The second rig carries NO directional source and is NOT bound: a second directional
    // source in one world is the attach-trap clash by construction and would fire that
    // (unrelated) Error, and the fence under test is the SEED, not the bind.
    FSunRig Second = MakeSunRig(Fx.World, ERigShape::LightIsRoot, /*bWithDirectionalSource*/ false);
    Second.Driver->PreviewHour = 3.0f;
    Second.Driver->bSeedThermalClockAtBeginPlay = true;
    Second.Driver->SeedThermalClockFromPreviewHour();

    TestEqual(TEXT("the refused second seeder left the first's hour standing"),
              Subsys->GetTimeOfDayHours(), 9.0f, 1e-4f);
    TestTrue(TEXT("...and the recorded seeder is still the first driver"),
             Subsys->ClockSeededBy.Get() == First.Driver);

    // The claim's OWNER is refused too, and this is the assertion that changed in the fix
    // round: the first seed itself went through SetTimeOfDayHours, which set
    // bClockWrittenAtRuntime, so a SECOND seed by the same component is now
    // RefusedAlreadyWritten. That is not pedantry — a streamed sublevel's
    // RemoveFromWorld/AddToWorld re-runs BeginPlay on this very component, and the claim
    // alone (idempotent for its owner) would have waved that through and dragged a clock
    // the harness had since moved back to PreviewHour.
    First.Driver->PreviewHour = 16.0f;
    First.Driver->SeedThermalClockFromPreviewHour();
    TestEqual(TEXT("the claim's owner may NOT seed again — its own first seed wrote the clock"),
              Subsys->GetTimeOfDayHours(), 9.0f, 1e-4f);

    First.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 7 — the SECOND-WRITER FENCE: in a GAME world, bPreviewInEditor has no effect on the
//     light whatsoever. The sun follows the clock and only the clock. If this ever goes
//     red, the light rides PreviewHour while every thermal level is still seeded from
//     TimeOfDay_Hours — a sun that disagrees with the solve, which is the whole class of
//     defect URsSunDriverComponent exists to close.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverGameWorldIgnoresPreviewTest,
    "RealisticSensors.Thermal.SunDriver.GameWorldIgnoresPreview",
    TestFlags)
bool FRSSunDriverGameWorldIgnoresPreviewTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    TestTrue(TEXT("this fixture's world really IS a game world"), Fx.World->IsGameWorld());

    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
    const float YawAtNoon = 90.0f;
    Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;
    Rig.Driver->bPreviewInEditor = true;
    Rig.Driver->PreviewHour = 3.0f;                     // far from the clock, at every hour tested
    Rig.Driver->bSeedThermalClockAtBeginPlay = false;   // no seed: preview alone must not move the sun

    Rig.Driver->BindToThermalClock();
    Subsys->SetTimeOfDayHours(14.0f);

    // BeginPlay unregisters this tick in a game world; call it anyway — being unregistered
    // is a performance choice, being INERT is the contract, and only the second survives a
    // future caller that ticks the component by hand.
    Rig.Driver->TickComponent(1.0f / 60.0f, LEVELTICK_All, /*ThisTickFunction*/ nullptr);

    CheckSourceVectorFollowsArc(*this, Rig, 14.0f, YawAtNoon, TEXT("game-world-preview-on"));

    const FRotator At14 = ExpectedRotation(14.0f, YawAtNoon);
    const FRotator LightRot = Rig.Light->GetComponentRotation();
    TestTrue(FString::Printf(TEXT("game world: light pitch %.4f is the CLOCK's 14:00 arc %.4f, not PreviewHour's"),
                             LightRot.Pitch, At14.Pitch),
             FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Pitch, At14.Pitch)) < 0.1f);
    TestTrue(FString::Printf(TEXT("game world: light yaw %.4f is the CLOCK's 14:00 arc %.4f, not PreviewHour's"),
                             LightRot.Yaw, At14.Yaw),
             FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Yaw, At14.Yaw)) < 0.1f);

    // The 03:00 arc is 110.1 deg of pitch away from the 14:00 one (+49.50 vs -60.62), so
    // the assertions above could not pass by coincidence had the preview hour been applied.
    const FRotator At3 = ExpectedRotation(3.0f, YawAtNoon);
    TestTrue(FString::Printf(TEXT("...and NOT PreviewHour's 03:00 pitch %.4f"), At3.Pitch),
             FMath::Abs(FMath::FindDeltaAngleDegrees(LightRot.Pitch, At3.Pitch)) > 1.0f);

    TestEqual(TEXT("preview does not write the clock in a game world either"),
              Subsys->GetTimeOfDayHours(), 14.0f, 1e-4f);

    Rig.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 8 — a seed is a START hour, not a runtime writer. Once ANYTHING has moved the clock at
//     runtime the seed stands down, because BeginPlay is not once per world: a streamed
//     sublevel's RemoveFromWorld/AddToWorld re-runs it on the SAME driver and a cell reload
//     builds a NEW one (whose claim the weak ClockSeededBy would grant). Without this a rig
//     arriving after the harness's set_time_of_day(14, rate 0) drags the clock to its own
//     PreviewHour while every level already cold-started at 14 keeps 14's T_eq — the clock
//     is frozen, so dt is 0 in AdvanceLevels and nothing ever corrects it.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverSeedRefusedAfterRuntimeWriteTest,
    "RealisticSensors.Thermal.SunDriver.SeedRefusedAfterRuntimeWrite",
    TestFlags)
bool FRSSunDriverSeedRefusedAfterRuntimeWriteTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    AddExpectedError(TEXT("has already been written at runtime"),
                     EAutomationExpectedErrorFlags::Contains, 0);

    TestFalse(TEXT("a fresh world has not had its clock written at runtime"),
              Subsys->bClockWrittenAtRuntime);

    // The harness gets there first — set_time_of_day(14, rate 0), the stage recipe.
    const float YawAtNoon = 90.0f;
    Subsys->SetTimeOfDayHours(14.0f);
    TestTrue(TEXT("SetTimeOfDayHours records that the clock was written at runtime"),
             Subsys->bClockWrittenAtRuntime);

    // A level cold-started against the harness's hour: this is what a late seed strands.
    const FThermalLevelKey KSlab = TypeKey(TEXT("Slab"));
    Subsys->GetOrCreateLevel(KSlab);
    Subsys->ColdStartLevels();
    const float T_At14 = Subsys->GetLevel(KSlab)->T_C;

    // ...and only THEN does the streamed rig arrive and run its BeginPlay pair.
    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
    Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;
    Rig.Driver->PreviewHour = 9.0f;
    Rig.Driver->bSeedThermalClockAtBeginPlay = true;
    Rig.Driver->BindToThermalClock();
    Rig.Driver->SeedThermalClockFromPreviewHour();

    TestEqual(TEXT("the late rig did NOT drag the clock back to its PreviewHour"),
              Subsys->GetTimeOfDayHours(), 14.0f, 1e-4f);
    TestTrue(TEXT("a refused seeder leaves no claim behind"),
             Subsys->ClockSeededBy.Get() == nullptr);
    TestEqual(TEXT("the level seeded at the harness's hour still holds that hour's T_eq"),
              Subsys->GetLevel(KSlab)->T_C, T_At14, 1e-3f);

    // The sun still follows the CLOCK, as it always does — the refusal is about who chooses
    // the start hour, not about whether the rig is driven.
    CheckSourceVectorFollowsArc(*this, Rig, 14.0f, YawAtNoon, TEXT("late-rig"));

    Rig.Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 9 — the seed cold-starts the levels that ALREADY exist. A thermal sensor can be
//     initialized inside another actor's BeginPlay (a USensorController's auto-started session,
//     or a sensor joining a running one), and InitializeSensor's FLevelColdStartDeferral seeds
//     every level on ITS scope exit — not at the capture — so such an actor whose BeginPlay
//     precedes this rig's has already frozen every level at the map's authored hour. Under
//     a frozen clock dt is 0 in AdvanceLevels, so without a re-seed those levels hold the
//     pre-seed T_eq for the whole run while the sun rides the seeded hour.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverSeedColdStartsExistingLevelsTest,
    "RealisticSensors.Thermal.SunDriver.SeedColdStartsExistingLevels",
    TestFlags)
bool FRSSunDriverSeedColdStartsExistingLevelsTest::RunTest(const FString& Parameters)
{
    const float YawAtNoon  = 90.0f;
    const float SeedHour   = 2.0f;   // night: the sun is below the horizon, solar goes to 0
    const FThermalLevelKey KSlab   = TypeKey(TEXT("Slab"));
    const FThermalLevelKey KPinned = TypeKey(TEXT("Engine"));

    // Two worlds built identically up to the pre-seed state, then finished two different
    // ways: one by the driver's seed, one by the hand sequence the seed has to reproduce
    // (set_time_of_day -> cold start). INDEPENDENT PRODUCERS, which is the stronger check
    // either way: it fences the seed against the documented hand recipe rather than against
    // its own output.
    //
    // HISTORY, because the shape of this test is a scar: ColdStartLevels used to be
    // NON-IDEMPOTENT. ComputeEquilibrium_C linearises h_r = 4·ε·σ·T_m³ about the level's
    // CURRENT temperature, and both seed sites evaluated it ONCE, so a second cold start from
    // the first's answer landed somewhere else again (measured 2026-09-09: 3.383 then
    // 2.893 °C). A self-referential "an explicit cold start is now a no-op" check was written
    // first and went red on exactly that — which is how the cold start's path dependence was found. The seed now
    // iterates to a fixed point and IS idempotent; that property has its own test
    // (RealisticSensors.Thermal.LevelRegistry.ColdStartFixedPoint), which is where it belongs.
    float T_NoonSeed = 0.0f, T_AfterSeed = 0.0f;
    float T_NoonCtrl = 0.0f, T_AfterCtrl = 0.0f;

    // ---- world A: the driver's BeginPlay seed does it -----------------------
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
        if (!Subsys) { return false; }

        FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
        Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;
        Rig.Driver->PreviewHour = SeedHour;
        Rig.Driver->bSeedThermalClockAtBeginPlay = true;

        // Bind first, so the rig is aimed at the map's authored noon — the state a thermal
        // sensor initialized in an earlier BeginPlay would have cold-started its levels against.
        Rig.Driver->BindToThermalClock();
        TestEqual(TEXT("the clock still reads the map's authored hour"),
                  Subsys->GetTimeOfDayHours(), 12.0f, 1e-4f);

        Subsys->GetOrCreateLevel(KSlab);
        Subsys->ColdStartLevels();            // the earlier BeginPlay's seed, in effect
        T_NoonSeed = Subsys->GetLevel(KSlab)->T_C;
        Subsys->PinLevel(KPinned, 90.0f);     // declared state: the re-seed must not touch it

        Rig.Driver->SeedThermalClockFromPreviewHour();

        TestEqual(TEXT("the seed moved the clock to PreviewHour"),
                  Subsys->GetTimeOfDayHours(), SeedHour, 1e-4f);
        T_AfterSeed = Subsys->GetLevel(KSlab)->T_C;

        TestEqual(TEXT("the pinned level kept its pin through the seed"),
                  Subsys->GetLevel(KPinned)->T_C, 90.0f, 1e-4f);
        TestTrue(TEXT("...and is still pinned"), Subsys->GetLevel(KPinned)->bPinned);

        Rig.Driver->UnbindFromThermalClock();
    }

    // ---- world B: the hand sequence, as the control -------------------------
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
        if (!Subsys) { return false; }

        FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
        Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;
        Rig.Driver->bSeedThermalClockAtBeginPlay = false;   // this world seeds by hand
        Rig.Driver->BindToThermalClock();

        Subsys->GetOrCreateLevel(KSlab);
        Subsys->ColdStartLevels();
        T_NoonCtrl = Subsys->GetLevel(KSlab)->T_C;
        Subsys->PinLevel(KPinned, 90.0f);

        Subsys->SetTimeOfDayHours(SeedHour);
        Subsys->ColdStartLevels();
        T_AfterCtrl = Subsys->GetLevel(KSlab)->T_C;

        Rig.Driver->UnbindFromThermalClock();
    }

    TestEqual(FString::Printf(TEXT("the two worlds' pre-seed noon levels agree (%.4f vs %.4f)"),
                              T_NoonSeed, T_NoonCtrl),
              T_NoonSeed, T_NoonCtrl, 1e-3f);
    TestTrue(FString::Printf(
        TEXT("the PRE-EXISTING level left the noon T_eq (%.3f -> %.3f)"), T_NoonSeed, T_AfterSeed),
        FMath::Abs(T_AfterSeed - T_NoonSeed) > 1.0f);
    TestTrue(FString::Printf(
        TEXT("...downward: the sun is below the horizon at 02:00 (%.3f < %.3f)"),
        T_AfterSeed, T_NoonSeed),
        T_AfterSeed < T_NoonSeed);
    TestEqual(FString::Printf(
        TEXT("the seed reproduces set_time_of_day + ColdStartLevels exactly (%.4f vs %.4f)"),
        T_AfterSeed, T_AfterCtrl),
        T_AfterSeed, T_AfterCtrl, 1e-3f);

    // ---- world C: a seed that changes NOTHING must move nothing ------------
    // PreviewHour already equals the map's authored hour, so there is nothing to re-seed and
    // the skip is what the assertion below reads. This block was written when the cold start
    // was still path-dependent, and a redundant re-seed then moved the level by whole tenths
    // (15.615425 -> elsewhere). With the path-free seed a re-seed would land back within the seed's own
    // 1e-3 °C tolerance — but the assertion below holds at 1e-6, three decades tighter, so it
    // still catches the redundant CALL and not merely the old damage. The clock WRITE still
    // has to happen regardless: it is what records bClockWrittenAtRuntime, and skipping it
    // would leave the hour looking unchosen to the next rig that streams in.
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
        if (!Subsys) { return false; }

        FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
        Rig.Driver->YawAtSolarNoonDeg = YawAtNoon;
        Rig.Driver->PreviewHour = 12.0f;   // == the subsystem's authored TimeOfDay_Hours
        Rig.Driver->bSeedThermalClockAtBeginPlay = true;
        Rig.Driver->BindToThermalClock();

        Subsys->GetOrCreateLevel(KSlab);
        Subsys->ColdStartLevels();
        const float T_Before = Subsys->GetLevel(KSlab)->T_C;

        Rig.Driver->SeedThermalClockFromPreviewHour();

        TestEqual(TEXT("a same-hour seed leaves the clock where it was"),
                  Subsys->GetTimeOfDayHours(), 12.0f, 1e-4f);
        TestTrue(TEXT("...but still records the clock as written at runtime"),
                 Subsys->bClockWrittenAtRuntime);
        TestTrue(TEXT("...and still records the claim"),
                 Subsys->ClockSeededBy.Get() == Rig.Driver);
        TestEqual(FString::Printf(
            TEXT("...and does NOT re-cold-start: the level holds %.4f exactly"), T_Before),
            Subsys->GetLevel(KSlab)->T_C, T_Before, 1e-6f);

        Rig.Driver->UnbindFromThermalClock();
    }

    return true;
}

// ----------------------------------------------------------------------------
// 10 — `rs.Stage.ClearAll` must not dismantle the sun. The sun rig is SCENE STRUCTURE,
//      like AWeatherEnvironmentVolume: no stage attaches a directional source by RPC, so
//      a stage clear has no business destroying one.
//
//      The incident (2026-09-09): the guard was a NAME list. Six stage.json `skip_clear`
//      entries said `BP_ThermalSun`; the scene's rig was renamed `BP_ThermalSunNew`; the
//      clear stripped its directional component in REATTACH mode only (direct never runs
//      the clear), and the world solved every hour at zero solar — `[NoSun]` plus
//      `Land_PatternMean=0.0000 (flat sin(elev)=0.0000)`. A rename is an ordinary edit and
//      nothing rechecks that six JSON files still spell it the same way, so the guard is
//      now BY CLASS: never destroy a directional UThermalObjectComponent, and skip any
//      actor carrying a URsSunDriverComponent on all three layers.
//
//      RED (2026-09-09, both guards commented out in one build): "the DIRECTIONAL thermal
//      object survived the clear" false, "the sun-driver rig's own component survived too"
//      false, and "exactly ONE component was destroyed" read 3 rather than 1 — the clear
//      took the sun, the driver rig's component and the body, which is exactly the
//      reattach-mode defect. The COUNT assertion is what makes this specific: without it a
//      guard that skipped every actor would also pass the two survival checks.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverClearAllKeepsSunTest,
    "RealisticSensors.Thermal.SunDriver.ClearAllKeepsSun",
    TestFlags)
bool FRSSunDriverClearAllKeepsSunTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    auto AddThermalObject = [](AActor* Host, EThermalSourceShape Shape)
    {
        UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(Host);
        C->Shape    = Shape;
        C->Mobility = EComponentMobility::Movable;
        Host->AddInstanceComponent(C);
        C->RegisterComponent();
        return C;
    };

    // A — a sun rig with a DIRECTIONAL thermal object and NO driver. Covers the half of the
    //     fix the actor-level skip would miss: the component class is what RS reads.
    AActor* SunActor = Fx.World->SpawnActor<AActor>();
    check(SunActor);
    TWeakObjectPtr<UThermalObjectComponent> SunObj =
        AddThermalObject(SunActor, EThermalSourceShape::Directional);

    // B — ordinary stage authoring: a per-actor component the clear exists to remove.
    AActor* BodyActor = Fx.World->SpawnActor<AActor>();
    check(BodyActor);
    BodyActor->Tags.Add(FName(TEXT("RS_ThermalDynamic=30")));
    TWeakObjectPtr<UThermalObjectComponent> BodyObj =
        AddThermalObject(BodyActor, EThermalSourceShape::Point);

    // C — a driver rig whose thermal object is NOT directional. Covers the actor-level
    //     skip: the driver marks the whole actor as scene structure.
    AActor* DriverActor = Fx.World->SpawnActor<AActor>();
    check(DriverActor);
    URsSunDriverComponent* Driver = NewObject<URsSunDriverComponent>(DriverActor);
    DriverActor->AddInstanceComponent(Driver);
    Driver->RegisterComponent();
    TWeakObjectPtr<UThermalObjectComponent> DriverRigObj =
        AddThermalObject(DriverActor, EThermalSourceShape::Point);

    TestTrue(TEXT("the directional source is registered before the clear"),
             Subsys->FindDirectionalSource() == SunObj.Get());

    // The reattach-mode call, with an EMPTY skip list — the whole point is that no name is
    // needed any more.
    const int32 DestroyedCount = Subsys->ClearAllStageAuthoring(
        /*bThermalScene*/ true, /*bSensors*/ true, /*bOccluders*/ true,
        /*bAlsoStripTags*/ true, /*Skip*/ TArray<FString>());

    TestTrue(TEXT("the DIRECTIONAL thermal object survived the clear"), SunObj.IsValid());
    TestTrue(TEXT("...and RS can still resolve it, so the solar term is live"),
             Subsys->FindDirectionalSource() == SunObj.Get());
    TestTrue(TEXT("the sun-driver rig's own component survived too (actor skipped by class)"),
             DriverRigObj.IsValid());
    TestFalse(TEXT("the ordinary per-actor component was destroyed, as the clear intends"),
              BodyObj.IsValid());
    TestEqual(TEXT("exactly ONE component was destroyed — the tagged body's"),
              DestroyedCount, 1);
    TestEqual(TEXT("...and the clear still stripped that actor's RS_Thermal tag"),
              BodyActor->Tags.Num(), 0);

    return true;
}

// ----------------------------------------------------------------------------
// The night arc: a 12 h day reads what it always read at every hour; a day of any other
// length is below the horizon all night (the day half-sine, extended, came back up
// before dawn once the span fell under 8 h).
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverTwelveHourDayUnchangedTest,
    "RealisticSensors.Thermal.SunDriver.TwelveHourDayUnchanged",
    TestFlags)
bool FRSSunDriverTwelveHourDayUnchangedTest::RunTest(const FString& Parameters)
{
    // The arc is pure (no world, no clock): a bare component is enough.
    const URsSunDriverComponent* Driver = NewObject<URsSunDriverComponent>();
    if (!TestTrue(TEXT("precondition: the defaults are a 12 h day, 06:00-18:00"),
            Driver->SunriseHour == 6.0f && Driver->SunsetHour == 18.0f))
    {
        return false;
    }
    // The formula every shipped map was captured with: ONE sinusoid over the whole day.
    auto OldElevationDeg = [Driver](float Hours)
    {
        return Driver->MaxElevationDeg
            * FMath::Sin(PI * (Hours - Driver->SunriseHour) / (Driver->SunsetHour - Driver->SunriseHour));
    };
    for (int32 HalfHours = 0; HalfHours < 48; ++HalfHours)
    {
        const float H = 0.5f * HalfHours;
        TestEqual(FString::Printf(TEXT("h=%.1f: a 12 h day reads the same elevation as before"), H),
                  Driver->ElevationDegAtHour(H), OldElevationDeg(H), 1e-4f);
    }
    // The yaw of a day whose noon is 12:00 is the old expression at every hour of the clock,
    // bit for bit (the hours from noon are already in [-12, 12): nothing is done to them).
    for (int32 HalfHours = 0; HalfHours < 48; ++HalfHours)
    {
        const float H = 0.5f * HalfHours;
        const float OldYaw = Driver->YawAtSolarNoonDeg + Driver->AzimuthDegPerHour * (H - Driver->SolarNoonHour());
        TestTrue(FString::Printf(TEXT("h=%.1f: the yaw is bit-identical to the old expression (%.9g vs %.9g)"), H, Driver->YawDegAtHour(H), OldYaw),
                 Driver->YawDegAtHour(H) == OldYaw);
    }
    // Off the half-hour grid too. By DAY the value is the old one bit for bit: the day formula is
    // the old expression, and an hour already inside [0, 24) is not touched by the wrap.
    for (float H = 0.11f; H < 24.0f; H += 0.37f)
    {
        const float New = Driver->ElevationDegAtHour(H);
        const float Old = OldElevationDeg(H);
        TestEqual(FString::Printf(TEXT("h=%.2f: a 12 h day reads the same elevation as before"), H), New, Old, 1e-4f);
        if (H >= 6.0f && H <= 18.0f)
        {
            TestTrue(FString::Printf(TEXT("h=%.2f (day): bit-identical to the old formula (%.9g vs %.9g)"), H, New, Old), New == Old);
        }
        else
        {
            TestTrue(FString::Printf(TEXT("h=%.2f (night): not above the horizon (%.9g)"), H, New), New <= 0.0f);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverShortDayNightTest,
    "RealisticSensors.Thermal.SunDriver.ShortDayNightBelowHorizon",
    TestFlags)
bool FRSSunDriverShortDayNightTest::RunTest(const FString& Parameters)
{
    URsSunDriverComponent* Driver = NewObject<URsSunDriverComponent>();
    Driver->SunriseHour = 9.0f;    // a 6 h winter day
    Driver->SunsetHour = 15.0f;

    for (int32 HalfHours = 0; HalfHours < 48; ++HalfHours)
    {
        const float H = 0.5f * HalfHours;
        const float Elev = Driver->ElevationDegAtHour(H);
        if (H > 9.0f && H < 15.0f)
        {
            TestTrue(FString::Printf(TEXT("h=%.1f (day): the sun is up (%.4f deg)"), H, Elev), Elev > 0.0f);
        }
        else if (H < 9.0f || H > 15.0f)
        {
            TestTrue(FString::Printf(TEXT("h=%.1f (night): the sun is not above the horizon (%.4f deg)"), H, Elev), Elev <= 0.0f);
        }
        else
        {
            TestEqual(FString::Printf(TEXT("h=%.1f: on the horizon at sunrise / sunset"), H), Elev, 0.0f, 1e-3f);
        }
    }
    TestEqual(TEXT("the day arc keeps its peak at solar noon"), Driver->ElevationDegAtHour(12.0f), Driver->MaxElevationDeg, 1e-3f);
    // Not clamped to the horizon: the night has its own arc, lowest at solar midnight.
    TestEqual(TEXT("solar midnight is as far below the horizon as noon is above it"),
              Driver->ElevationDegAtHour(0.0f), -Driver->MaxElevationDeg, 1e-3f);
    // Hours outside one day wrap.
    TestEqual(TEXT("hour 27 is hour 3"), Driver->ElevationDegAtHour(27.0f), Driver->ElevationDegAtHour(3.0f), 1e-3f);
    TestEqual(TEXT("hour -3 is hour 21"), Driver->ElevationDegAtHour(-3.0f), Driver->ElevationDegAtHour(21.0f), 1e-3f);
    // Off the half-hour grid, and right at the dawn and dusk edges: never a hair above the horizon
    // at night (float PI must not leak a positive value through the night arc).
    for (float H = 0.11f; H < 24.0f; H += 0.37f)
    {
        const float Elev = Driver->ElevationDegAtHour(H);
        TestTrue(FString::Printf(TEXT("h=%.2f: %s (%.9g deg)"), H, (H > 9.0f && H < 15.0f) ? TEXT("up by day") : TEXT("not up by night"), Elev),
                 (H > 9.0f && H < 15.0f) ? Elev > 0.0f : Elev <= 0.0f);
    }
    for (const float H : { 8.9999f, 8.999999f, 15.00001f, 15.0001f, 23.99999f })
    {
        TestTrue(FString::Printf(TEXT("h=%.6f (night edge): not above the horizon (%.9g deg)"), H, Driver->ElevationDegAtHour(H)),
                 Driver->ElevationDegAtHour(H) <= 0.0f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// Sunrise AFTER sunset is a day that wraps midnight; equal hours are no day at all.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverWrappedDayTest,
    "RealisticSensors.Thermal.SunDriver.DayWrapsMidnight",
    TestFlags)
bool FRSSunDriverWrappedDayTest::RunTest(const FString& Parameters)
{
    URsSunDriverComponent* Driver = NewObject<URsSunDriverComponent>();
    Driver->SunriseHour = 18.0f;   // up at 18:00, down at 06:00: a 12 h day across midnight
    Driver->SunsetHour = 6.0f;

    TestEqual(TEXT("00:00 is this day's solar noon: the peak"), Driver->ElevationDegAtHour(0.0f), Driver->MaxElevationDeg, 1e-3f);
    TestEqual(TEXT("...and SolarNoonHour says so"), Driver->SolarNoonHour(), 0.0f, 1e-4f);
    TestEqual(TEXT("12:00 is its solar midnight: as far below"), Driver->ElevationDegAtHour(12.0f), -Driver->MaxElevationDeg, 1e-3f);
    TestEqual(TEXT("on the horizon at sunrise"), Driver->ElevationDegAtHour(18.0f), 0.0f, 1e-3f);
    TestEqual(TEXT("on the horizon at sunset"), Driver->ElevationDegAtHour(6.0f), 0.0f, 1e-3f);
    for (float H = 0.11f; H < 24.0f; H += 0.37f)
    {
        const float Elev = Driver->ElevationDegAtHour(H);
        const bool bDay = H > 18.0f || H < 6.0f;
        TestTrue(FString::Printf(TEXT("h=%.2f: %s (%.9g deg)"), H, bDay ? TEXT("up (the wrapped day)") : TEXT("not up (its night)"), Elev),
                 bDay ? Elev > 0.0f : Elev <= 0.0f);
    }

    // A short wrapped day: 22:00 -> 02:00 (4 h), a 20 h night.
    Driver->SunriseHour = 22.0f;
    Driver->SunsetHour = 2.0f;
    TestEqual(TEXT("22->02: the peak at 00:00"), Driver->ElevationDegAtHour(0.0f), Driver->MaxElevationDeg, 1e-3f);
    TestEqual(TEXT("22->02: the lowest point at 12:00"), Driver->ElevationDegAtHour(12.0f), -Driver->MaxElevationDeg, 1e-3f);
    TestTrue(TEXT("22->02: up at 23:00 and 01:00"), Driver->ElevationDegAtHour(23.0f) > 0.0f && Driver->ElevationDegAtHour(1.0f) > 0.0f);
    TestTrue(TEXT("22->02: not up at 03:00 and 21:00"), Driver->ElevationDegAtHour(3.0f) <= 0.0f && Driver->ElevationDegAtHour(21.0f) <= 0.0f);

    // The yaw sweeps on through midnight, the middle of this day: no step but the sweep's own.
    // (Its one seam is at solar midnight, 12:00 here.) A rate other than 15 deg/h, where a 24 h
    // step is not a whole turn and so cannot hide.
    Driver->SunriseHour = 18.0f;
    Driver->SunsetHour = 6.0f;
    Driver->AzimuthDegPerHour = 10.0f;
    constexpr float Spacing = 0.25f;
    for (float SinceSunrise = 0.0f; SinceSunrise < 12.0f; SinceSunrise += Spacing)
    {
        const float H0 = FMath::Fmod(18.0f + SinceSunrise, 24.0f);
        const float H1 = FMath::Fmod(18.0f + SinceSunrise + Spacing, 24.0f);
        const float StepDeg = Driver->YawDegAtHour(H1) - Driver->YawDegAtHour(H0);
        TestEqual(FString::Printf(TEXT("18->06 at 10 deg/h: the yaw step from %.2f to %.2f is the sweep's own"), H0, H1),
                  StepDeg, 10.0f * Spacing, 1e-3f);
    }
    TestEqual(TEXT("18->06: the yaw at solar noon (00:00) is YawAtSolarNoonDeg"), Driver->YawDegAtHour(0.0f), Driver->YawAtSolarNoonDeg, 1e-4f);
    TestEqual(TEXT("18->06: hour 24 reads as hour 0"), Driver->YawDegAtHour(24.0f), Driver->YawDegAtHour(0.0f), 1e-4f);
    Driver->AzimuthDegPerHour = 15.0f;

    // Equal hours: no day. Zero at every hour, said once per component however often it is asked.
    Driver->SunriseHour = 7.0f;
    Driver->SunsetHour = 7.0f;
    AddExpectedMessagePlain(TEXT("SunriseHour equals SunsetHour"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    for (const float H : { 0.0f, 7.0f, 12.0f, 19.0f, 23.5f })
    {
        TestEqual(FString::Printf(TEXT("h=%.1f: a day of no length has no arc"), H), Driver->ElevationDegAtHour(H), 0.0f);
    }
    return true;
}

// ----------------------------------------------------------------------------
// ApplyHour refuses a non-finite hour (testbed 2.1i): no NaN rotation reaches a driven
// component's SetWorldRotation — the rig keeps the last finite aim — and it says so with a
// Warning, once until a finite hour is applied again.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverNonFiniteHourRefusedTest,
    "RealisticSensors.Thermal.SunDriver.NonFiniteHourRefused",
    TestFlags)
bool FRSSunDriverNonFiniteHourRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);

    Rig.Driver->ApplyHour(10.0f);
    const FRotator AtTen = Rig.Source->GetComponentRotation();
    const FRotator LightAtTen = Rig.Light->GetComponentRotation();

    AddExpectedMessagePlain(TEXT("ApplyHour refused"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 2);
    for (const float Bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                             -std::numeric_limits<float>::infinity() })
    {
        Rig.Driver->ApplyHour(Bad);
        TestFalse(FString::Printf(TEXT("ApplyHour(%f): the source's rotation holds no NaN"), Bad),
                  Rig.Source->GetComponentRotation().ContainsNaN());
        TestTrue(FString::Printf(TEXT("ApplyHour(%f): the source keeps its 10 h aim"), Bad),
                 Rig.Source->GetComponentRotation().Equals(AtTen, 1.0e-4f));
        TestTrue(FString::Printf(TEXT("ApplyHour(%f): the light keeps its 10 h aim"), Bad),
                 Rig.Light->GetComponentRotation().Equals(LightAtTen, 1.0e-4f));
    }

    // A finite hour aims again and re-arms the Warning: the next bad hour is said once more.
    Rig.Driver->ApplyHour(14.0f);
    TestTrue(TEXT("a finite hour after them aims the rig"),
             FMath::Abs(FMath::FindDeltaAngleDegrees(Rig.Source->GetComponentRotation().Pitch,
                                                     -Rig.Driver->ElevationDegAtHour(14.0f))) < 0.1f);
    Rig.Driver->ApplyHour(std::numeric_limits<float>::quiet_NaN());
    TestFalse(TEXT("...and the next NaN is refused too"), Rig.Source->GetComponentRotation().ContainsNaN());
    return true;
}

// ----------------------------------------------------------------------------
// A non-finite PreviewHour is not seeded (testbed 2.1i review): the BeginPlay seed takes no claim,
// writes no hour, logs no "seeded" line and re-seeds no level; it says so with a Warning. A finite
// PreviewHour after it seeds as usual.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSunDriverNonFiniteSeedHourTest,
    "RealisticSensors.Thermal.SunDriver.NonFiniteSeedHourNotSeeded",
    TestFlags)
bool FRSSunDriverNonFiniteSeedHourTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    FSunRig Rig = MakeSunRig(Fx.World, ERigShape::LightIsRoot);
    const float Authored = Subsys->GetTimeOfDayHours();

    RealisticSensorsTests::FTextCapture Seeded(TEXT("seeded the thermal clock"));
    AddExpectedMessagePlain(TEXT("not seeding a non-finite PreviewHour"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    Rig.Driver->bSeedThermalClockAtBeginPlay = true;
    Rig.Driver->PreviewHour = std::numeric_limits<float>::quiet_NaN();
    Rig.Driver->SeedThermalClockFromPreviewHour();
    TestEqual(TEXT("the clock keeps its hour"), Subsys->GetTimeOfDayHours(), Authored, 0.0f);
    TestFalse(TEXT("...and is still unwritten at runtime"), Subsys->bClockWrittenAtRuntime);
    TestTrue(TEXT("...no seed claim was taken"), Subsys->ClockSeededBy.Get() == nullptr);
    TestEqual(TEXT("...and no 'seeded' line was logged"), Seeded.Num(), 0);

    Rig.Driver->PreviewHour = 3.0f;
    Rig.Driver->SeedThermalClockFromPreviewHour();
    TestEqual(TEXT("a finite PreviewHour after it seeds"), Subsys->GetTimeOfDayHours(), 3.0f, 1.0e-5f);
    TestEqual(TEXT("...and says so once"), Seeded.Num(), 1);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
