// ThermalTimeSourceTests.cpp — IThermalTimeSource: an owner of the time of day OUTSIDE RS
// (ADR-0037; the optional RealisticSensorsTempo plugin is the intended one). Everything here runs
// against a FAKE owner, because RS core never names the real one: the hook is the contract.
//
// What is fenced: the owner drives the one clock (hour AND continuous thermal seconds, the rate
// ignored); a jump snaps the hour without marching physics across it; every RS writer of the clock
// is refused with an Error naming the owner (DiurnalSpinup only when it would end off the owner's
// hour); the owner's sun is THE sun; a URsSunDriverComponent goes inert; the deep-ground seed
// samples the owner's elevation and never the driver's; clearing the owner hands the clock back;
// and the owner-physics clock option: FollowOwner by default, so a frozen owner day
// freezes physics, or WorldSeconds, physics on world seconds while the hour stays the owner's.
//
// RED CHECKS — every test here has been SHOWN to fail (2026-09-29, RS 83b3f3a + this change):
//   1. The hook DECLARED but not wired (SetTimeSource only stored the pointer; the public setter
//      returned true; `Refusal` never set). All 7 red — the thermal host project's evidence folder, phase3\timesource_red.log:
//      DrivesTheClock (0 samples; hour 12.0139 / +50 s from rate x dt, not 10.0 / +60 s),
//      JumpSnaps (+50 s across the "jump"), RefusesRsClockWriters (every writer moved the clock —
//      spin-up +36600 s), OwnerSunWins (the first-registered rival stayed the sun), DeepSeed (0
//      elevation calls; the seed took the driver's arc, 27.36 vs the no-sun 17.36), ClearingRestores
//      (the setter moved the clock while owned), SunDriverIsInert — but THAT one only on its
//      precondition: with Tick unwired the owner never moved the clock, so the driver had nothing
//      to follow. Hence check 2.
//   2. One mutated build after green: ApplyHour's owner guard disabled, and the seed's refused-
//      setter `return` removed -> SunDriverIsInert red on all three value assertions (h=8 light
//      P=-35.000 Y=30.000 and h=17 P=-18.117 Y=165.000 where 14:00's P=-60.622 Y=120.000 had to
//      stand; the sentinel level cold-started 99 -> 15.692) —
//      the thermal host project's evidence folder, phase3\timesource_mutant_driver.log. Restored; green re-run.
//   3. Review fix round (2026-09-30), two mutated builds, each defect in the code under test:
//      set 1 (timesource_fix2_mutant1.log) — the driver's inert latch never set -> SunDriverIsInert
//      "found 3 time(s)" against exactly 2 (NOTE: its pattern is added ONCE; the expectations are a
//      set keyed on the pattern, and a second identical AddExpectedError silently replaced the first
//      in the original version of this test); the console refusal not written to Ar ->
//      RefusesRsClockWriters and RpcSurfacesTheOwner read an EMPTY reply; SetTimeSource not
//      sampling -> SnapsOwnerHourOnSet (0 samples, clock 12 not 7); the non-finite guard off -> the
//      clock read nan; the fallback-sun Warning deleted -> OwnerSunWins and SunDriverIsInert "found
//      0 time(s)"; a 3-min spin-up tolerance -> the 2-min case ran (+21720 s); the spin-up snapping
//      to its target -> 0.005 where the owner's 23.99 had to stand; time_owner hard-coded "RS" ->
//      RpcSurfacesTheOwner. Set 2 (timesource_fix2_mutant2.log) — the latch never re-armed ->
//      SunDriverIsInert 1 against 2; the no-owner Tick writing the hour with no step integrated ->
//      NoOwnerTickUnchanged; a later rival not reported -> OwnerSunWins 1 against 2. Restored.
//   4. The owner-physics clock option (2026-09-30), logs in a subfolder of the thermal host project's evidence folder:
//      the enum + setter DECLARED, Tick/console/RPC/provenance not wired (timesource_red.log) ->
//      WorldSecondsModeRunsWhileOwnerFrozen (+0 s where 1.0 s of world time ran; +60 s from the
//      owner's span where 0.5 s had to), WorldSecondsGuardsDeltaTime (a good tick +0 s),
//      OwnerPhysicsClockSurfaces (field absent, empty console replies), Sink.ConfigRecordsProvenance
//      (field absent). OwnerRateZeroFreezesByDefault is the PRE-EXISTING behaviour, so it could only
//      be green there; one mutated build after green (timesource_mutant.log: the default flipped to
//      WorldSeconds, the DeltaTime guard off) -> OwnerRateZeroFreezesByDefault (+1.5 s, default
//      "world_seconds") and WorldSecondsGuardsDeltaTime (-1.43e8 s after NaN/-1/Inf). Restored.
//   5. The review fix round for item 4 (2026-09-30), two mutated builds after green, same folder:
//      tests_fix_mutantA.log — the no-owner path running WorldSeconds on dt -> NoOwnerWorldSecondsIsInert
//      (+0.5 s at rate 0; +1.0 s where 10x had to give 5 s); provenance hard-coded follow_owner ->
//      Sink.ConfigRecordsProvenance; thermal_stats read LIVE at export -> OwnerPhysicsClockPerFrame
//      (frame 7 said follow_owner); the mid-session Warning off -> OwnerPhysicsClockMidSessionWarns
//      (found 0). tests_fix_mutantB.log — a one-way setter (FollowOwner ignored) ->
//      SwitchBackRestoresOwnerSpan, C++ and console rounds. Restored. (The two-argument ERROR case
//      in SwitchBackRestoresOwnerSpan was not mutated.)
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.TimeSource; Quit"

#include "Misc/AutomationTest.h"
#include "../TestThermalFrames.h"
#include "../TestWorldHelpers.h"
#include "../TestThermalClock.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Misc/StringOutputDevice.h"
#include <limits>
#include "Components/DirectionalLightComponent.h"
#include "Control/RsSunDriverComponent.h"
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalTimeSource.h"
#include "Control/ThermalWorldSubsystem.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Thermal/ThermalLevelRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The owner's name, as every refusal must spell it. Deliberately not "Tempo": a test that
     *  passed because RS core had hard-coded the real owner's name would be a false green. */
    const TCHAR* const OwnerName = TEXT("FakeTimeOwner");

    /** A scripted owner. `Next` is what the following Sample() returns; the counters are what the
     *  tests read back. */
    class FFakeTimeSource : public IThermalTimeSource
    {
    public:
        FSample Next;
        int32 SampleCalls = 0;
        mutable int32 ElevationCalls = 0;
        /** Elevation at an hour, degrees. Default: the sun never rises. */
        TFunction<float(float)> ElevationAtHour = [](float) { return -10.0f; };
        TWeakObjectPtr<UThermalObjectComponent> Sun;

        virtual FString GetSourceName() const override { return OwnerName; }
        virtual FSample Sample() override { ++SampleCalls; return Next; }
        virtual float SunElevationDegAtHour(float Hour) const override
        {
            ++ElevationCalls;
            return ElevationAtHour(Hour);
        }
        virtual UThermalObjectComponent* GetSun() const override { return Sun.Get(); }
    };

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

    /** A directional thermal source on its own actor — made the way the RsSunDriver tests make
     *  one (Movable, so a driver could aim it). Registered unless asked not to be. */
    UThermalObjectComponent* MakeDirectionalSource(UWorld* World, bool bRegister = true)
    {
        AActor* Actor = World->SpawnActor<AActor>();
        check(Actor);
        UThermalObjectComponent* Source = NewObject<UThermalObjectComponent>(Actor);
        Source->Shape = EThermalSourceShape::Directional;
        Source->Mobility = EComponentMobility::Movable;
        Source->Temperature_C = 5500.0f;
        Source->bSkipDynamics = true;
        Actor->SetRootComponent(Source);
        Actor->AddInstanceComponent(Source);
        if (bRegister) { Source->RegisterComponent(); }
        return Source;
    }

    /** A Type-scope level key — the cheapest real level to park in the registry, so a one-shot
     *  solve has something to solve and cannot be refused for an EMPTY registry instead. */
    FThermalLevelKey TypeKey(const TCHAR* Name)
    {
        FThermalLevelKey K;
        K.Scope = EThermalLevelScope::Type;
        K.Name  = FName(Name);
        return K;
    }

    /** The subsystem's owner-physics clock in its external spelling, so a failed TestEqual prints both. */
    FString OwnerClockName(const UThermalWorldSubsystem& Subsys)
    {
        return UThermalWorldSubsystem::OwnerPhysicsClockName(Subsys.GetOwnerPhysicsClock());
    }

    /** One console line, as a user or exec_console_command would type it, routed to `World`.
     *  Returns what the command wrote to its OUTPUT DEVICE — which is all exec_console_command
     *  hands back to a client. */
    FString RunConsole(UWorld* World, const TCHAR* Line)
    {
        FStringOutputDevice Out;
        Out.SetAutoEmitLineTerminator(true);
        IConsoleManager::Get().ProcessUserConsoleInput(Line, Out, World);
        return FString(Out);
    }
}

// ----------------------------------------------------------------------------
// 1 — the owner DRIVES the one clock: the hour is the owner's and the thermal seconds are the
//     owner's continuous span, whatever DeltaTime and the rate say (and at rate 0 too).
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceDrivesTheClockTest,
    "RealisticSensors.Thermal.TimeSource.DrivesTheClock",
    TestFlags)
bool FRSTimeSourceDrivesTheClockTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    // The span is the advance in FollowOwner only; a project may start its worlds in WorldSeconds.
    RealisticSensorsTests::FScopedOwnerPhysicsClock Clock(*Subsys, EThermalOwnerPhysicsClock::FollowOwner);

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(Fx.World);
    Subsys->SetTimeSource(Fake);

    // Rate x DeltaTime would integrate 100 x 0.5 = 50 s and move the hour to 12:00:50. The owner
    // says 60 s and 10:00. 60 s is over the 4-step cap, so the tick stretches its steps to cover
    // all of it (4 x 15 s) — the same machinery the rate path uses.
    Subsys->TimeOfDayRate_hours_per_sec = 100.0f / 3600.0f;
    const double TS0 = Subsys->GetThermalSeconds();
    const int32 Calls0 = Fake->SampleCalls;
    Fake->Next.TimeOfDayHours    = 10.0f;
    Fake->Next.ContinuousSeconds = 60.0;
    Subsys->Tick(0.5f);

    TestEqual(TEXT("one tick sampled the owner once"), Fake->SampleCalls - Calls0, 1);
    TestEqual(TEXT("the hour is the owner's 10:00, not 12:00 + rate x dt"),
              Subsys->GetTimeOfDayHours(), 10.0f, 1e-4f);
    TestEqual(TEXT("ThermalSeconds advanced by the owner's 60 s, not rate x dt's 50 s"),
              Subsys->GetThermalSeconds() - TS0, 60.0, 1e-3);

    // Rate 0 is "frozen" for RS's own clock. Under an owner it means nothing: the owner's clock ran.
    Subsys->TimeOfDayRate_hours_per_sec = 0.0f;
    const double TS1 = Subsys->GetThermalSeconds();
    Fake->Next.TimeOfDayHours    = 10.5f;
    Fake->Next.ContinuousSeconds = 30.0;
    Subsys->Tick(0.5f);

    TestEqual(TEXT("at rate 0 the hour still follows the owner (10:30)"),
              Subsys->GetTimeOfDayHours(), 10.5f, 1e-4f);
    TestEqual(TEXT("at rate 0 ThermalSeconds still advanced by the owner's 30 s"),
              Subsys->GetThermalSeconds() - TS1, 30.0, 1e-3);

    Subsys->SetTimeSource(nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// 2 — a JUMP: the owner's hour moves with no continuous span. The hour snaps; physics does not
//     march across the gap.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceJumpSnapsHourTest,
    "RealisticSensors.Thermal.TimeSource.JumpSnapsHourWithoutMarching",
    TestFlags)
bool FRSTimeSourceJumpSnapsHourTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    // "Did not march" is FollowOwner's: in WorldSeconds the tick's 0.5 world seconds are physics time.
    RealisticSensorsTests::FScopedOwnerPhysicsClock Clock(*Subsys, EThermalOwnerPhysicsClock::FollowOwner);

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(Fx.World);
    Subsys->SetTimeSource(Fake);

    // A running RS rate, so a tick that ignored the owner would visibly integrate 50 s.
    Subsys->TimeOfDayRate_hours_per_sec = 100.0f / 3600.0f;
    const double TS0 = Subsys->GetThermalSeconds();
    Fake->Next.TimeOfDayHours    = 16.0f;
    Fake->Next.ContinuousSeconds = 0.0;
    Subsys->Tick(0.5f);

    TestEqual(TEXT("the hour snapped to the owner's 16:00"), Subsys->GetTimeOfDayHours(), 16.0f, 1e-4f);
    TestEqual(TEXT("ThermalSeconds did not move across the jump"),
              Subsys->GetThermalSeconds(), TS0, 1e-9);

    Subsys->SetTimeSource(nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// 3 — every RS writer of the clock is REFUSED while an owner is set, each with an Error naming
//     the owner, and each leaves the hour, the thermal seconds and the rate where they were.
//     DiurnalSpinup is the one exception, and only when it ends ON the owner's hour.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceRefusesRsClockWritersTest,
    "RealisticSensors.Thermal.TimeSource.RefusesRsClockWriters",
    TestFlags)
bool FRSTimeSourceRefusesRsClockWritersTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // Something to solve, so no call below can be refused for an empty registry instead.
    Subsys->RegisterLevel(TypeKey(TEXT("TimeSourceRefusal")), FMaterialThermal(), FVector::ZeroVector);

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(Fx.World);
    Subsys->SetTimeSource(Fake);
    Subsys->TimeOfDayRate_hours_per_sec = 0.0f;

    Fake->Next.TimeOfDayHours    = 10.0f;
    Fake->Next.ContinuousSeconds = 0.0;
    Subsys->Tick(0.1f);
    TestEqual(TEXT("precondition: the owner put the clock at 10:00"), Subsys->GetTimeOfDayHours(), 10.0f, 1e-4f);

    // One Error per writer, each naming the writer and the owner. Exact counts: a refusal that
    // logged twice, or a writer that fell through to another writer's refusal, shows here.
    const FString Owned = FString::Printf(TEXT("the time of day is owned by %s"), OwnerName);
    AddExpectedErrorPlain(TEXT("SetTimeOfDayHours refused: ") + Owned, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("AdvanceSeconds refused: ") + Owned, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("rs.Thermal.SetTimeOfDay refused: ") + Owned, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("rs.Thermal.TimeMultiplier refused: ") + Owned, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("SetTimeOfDayRate refused: ") + Owned, EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("DiurnalSpinup refused: ") + Owned, EAutomationExpectedErrorFlags::Contains, 2);

    const float  Hour0 = Subsys->GetTimeOfDayHours();
    const double TS0   = Subsys->GetThermalSeconds();
    const float  Rate0 = Subsys->TimeOfDayRate_hours_per_sec;
    auto ExpectUnchanged = [&](const TCHAR* Writer)
    {
        TestEqual(FString::Printf(TEXT("%s: the hour is unchanged"), Writer),
                  Subsys->GetTimeOfDayHours(), Hour0, 1e-6f);
        TestEqual(FString::Printf(TEXT("%s: ThermalSeconds is unchanged"), Writer),
                  Subsys->GetThermalSeconds(), TS0, 1e-9);
        TestEqual(FString::Printf(TEXT("%s: the rate is unchanged"), Writer),
                  Subsys->TimeOfDayRate_hours_per_sec, Rate0, 1e-9f);
    };

    TestFalse(TEXT("the public setter reports the refusal"), Subsys->SetTimeOfDayHours(14.0f));
    ExpectUnchanged(TEXT("SetTimeOfDayHours(14)"));

    const FThermalAdvanceReport Adv = Subsys->AdvanceSeconds(600.0);
    TestEqual(TEXT("AdvanceSeconds advanced nothing"), Adv.SecondsAdvanced, 0.0, 1e-9);
    TestTrue(TEXT("AdvanceSeconds' report carries the refusal, naming the owner"),
             Adv.Refusal.Contains(OwnerName));
    ExpectUnchanged(TEXT("AdvanceSeconds(600)"));

    TestFalse(TEXT("the rate setter reports the refusal"), Subsys->SetTimeOfDayRate(60.0f / 3600.0f));
    ExpectUnchanged(TEXT("SetTimeOfDayRate(60/3600)"));

    // The console forms reply on their OUTPUT DEVICE — the only text exec_console_command returns
    // to a client — and a refusal must be visible THERE, marked, not only in the engine log.
    const FString SetOut = RunConsole(Fx.World, TEXT("rs.Thermal.SetTimeOfDay 5 0.5"));
    TestTrue(FString::Printf(TEXT("SetTimeOfDay's reply is marked REFUSED and names the owner: '%s'"), *SetOut),
             SetOut.StartsWith(TEXT("REFUSED:")) && SetOut.Contains(OwnerName));
    ExpectUnchanged(TEXT("rs.Thermal.SetTimeOfDay 5 0.5"));

    // The no-args forms only PRINT, keep working under an owner, and say who owns the clock. (The
    // EXACT count of 1 on "rs.Thermal.SetTimeOfDay refused" above also shows the print was not refused.)
    const FString PrintOut = RunConsole(Fx.World, TEXT("rs.Thermal.SetTimeOfDay"));
    TestTrue(FString::Printf(TEXT("SetTimeOfDay's print replies with the hour and the owner: '%s'"), *PrintOut),
             PrintOut.Contains(TEXT("TimeOfDay_Hours=10.000")) && PrintOut.Contains(FString::Printf(TEXT("time owner %s"), OwnerName))
             && !PrintOut.Contains(TEXT("REFUSED:")));
    ExpectUnchanged(TEXT("rs.Thermal.SetTimeOfDay (print)"));

    const FString MulOut = RunConsole(Fx.World, TEXT("rs.Thermal.TimeMultiplier 60"));
    TestTrue(FString::Printf(TEXT("TimeMultiplier's reply is marked REFUSED and names the owner: '%s'"), *MulOut),
             MulOut.StartsWith(TEXT("REFUSED:")) && MulOut.Contains(OwnerName));
    ExpectUnchanged(TEXT("rs.Thermal.TimeMultiplier 60"));
    const FString MulPrint = RunConsole(Fx.World, TEXT("rs.Thermal.TimeMultiplier"));
    TestTrue(FString::Printf(TEXT("TimeMultiplier's print names the owner: '%s'"), *MulPrint),
             MulPrint.Contains(FString::Printf(TEXT("time owner %s"), OwnerName)) && !MulPrint.Contains(TEXT("REFUSED:")));

    // A spin-up that would END away from the owner's hour: refused, nothing marched.
    const FThermalSolveReport Off = Subsys->DiurnalSpinup(14.0f, 4.0f, 600.0f, 200);
    TestEqual(TEXT("DiurnalSpinup to 14:00 under a 10:00 owner ran no steps"), Off.Iterations, 0);
    TestTrue(TEXT("DiurnalSpinup's refusal names the owner"), Off.Refusal.Contains(OwnerName));
    TestTrue(TEXT("DiurnalSpinup's refusal says it must end at the owner's hour"),
             Off.Refusal.Contains(TEXT("must end at")));
    ExpectUnchanged(TEXT("DiurnalSpinup(14)"));

    // The tolerance is one minute, not "about an hour": 2 minutes off is refused too.
    const FThermalSolveReport TwoMin = Subsys->DiurnalSpinup(10.0f + 2.0f / 60.0f, 4.0f, 600.0f, 200);
    TestTrue(TEXT("DiurnalSpinup to 2 min past the owner's hour is refused"),
             TwoMin.Iterations == 0 && TwoMin.Refusal.Contains(OwnerName));
    ExpectUnchanged(TEXT("DiurnalSpinup(10:02)"));

    // ...and one that ends ON the owner's hour runs: its march writes the hour as it goes (the
    // sun follows), and it lands where the owner already is.
    const FThermalSolveReport On = Subsys->DiurnalSpinup(10.0f, 4.0f, 600.0f, 200);
    TestTrue(TEXT("DiurnalSpinup to the owner's 10:00 ran"), On.Iterations > 0 && On.Components > 0);
    TestTrue(TEXT("DiurnalSpinup to the owner's hour is not refused"), On.Refusal.IsEmpty());
    TestEqual(TEXT("...and ends on the owner's hour"), Subsys->GetTimeOfDayHours(), 10.0f, 1e-4f);
    TestEqual(TEXT("...having advanced the one clock by its 6 h march"),
              Subsys->GetThermalSeconds() - TS0, 6.0 * 3600.0, 1e-3);

    // Within a minute, across midnight: the owner at 23:59.4, a spin-up to 00:00.3 (0.9 min apart).
    Fake->Next.TimeOfDayHours    = 23.99f;
    Fake->Next.ContinuousSeconds = 0.0;
    Subsys->Tick(0.1f);
    const FThermalSolveReport Wrap = Subsys->DiurnalSpinup(0.005f, 20.0f, 600.0f, 200);
    TestTrue(TEXT("a spin-up within 1 min of the owner's hour ACROSS MIDNIGHT runs"),
             Wrap.Iterations > 0 && Wrap.Refusal.IsEmpty());
    TestEqual(TEXT("...and ends on the OWNER's 23:59.4, not its own 00:00.3 target"),
              Subsys->GetTimeOfDayHours(), 23.99f, 1e-4f);

    Subsys->SetTimeSource(nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// 4 — the owner's sun IS the sun once it is registered, and what is reported always agrees with
//     FindDirectionalSource: a Warning while the solve falls back to a sun the owner does not aim
//     (its sun not registered yet, or gone), the two-suns Error per rival when the owner's sun
//     becomes the sun, and an Error for a rival that registers later. Once per transition.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceOwnerSunWinsTest,
    "RealisticSensors.Thermal.TimeSource.OwnerSunWins",
    TestFlags)
bool FRSTimeSourceOwnerSunWinsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    UThermalObjectComponent* Rival = MakeDirectionalSource(Fx.World);                        // registered FIRST
    UThermalObjectComponent* OwnerSun = MakeDirectionalSource(Fx.World, /*bRegister*/ false);  // not yet
    TestTrue(TEXT("precondition: without an owner the first-registered rival is the sun"),
             Subsys->FindDirectionalSource() == Rival);

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = OwnerSun;

    // Exact counts: once when the owner arrives before its sun, once when its sun goes away.
    AddExpectedErrorPlain(FString::Printf(TEXT("%s aims no registered sun"), OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 2);
    // Once when the owner's sun registers (the rival already there), once for a LATER rival. The
    // owner's own sun must never be reported as a rival of itself.
    AddExpectedErrorPlain(FString::Printf(TEXT("two suns: %s aims"), OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 2);

    // (a) the owner's sun is not registered: the rival stays the sun, and the Warning says so —
    //     it must NOT claim the owner's sun "is used".
    Subsys->SetTimeSource(Fake);
    TestTrue(TEXT("(a) with the owner's sun unregistered, the sun is still the rival"),
             Subsys->FindDirectionalSource() == Rival);
    Subsys->Tick(0.1f);   // an unchanged state is not re-reported on a tick

    // (b) the owner's sun registers: it wins, and the rival is reported.
    OwnerSun->RegisterComponent();
    TestTrue(TEXT("(b) the owner's registered sun is the sun"), Subsys->FindDirectionalSource() == OwnerSun);

    // (c) a later rival: reported, and does not take the sun.
    UThermalObjectComponent* LateRival = MakeDirectionalSource(Fx.World);
    TestTrue(TEXT("(c) a rival registering later does not take the sun"),
             Subsys->FindDirectionalSource() == OwnerSun && LateRival != OwnerSun);
    Subsys->Tick(0.1f);

    // (d) the owner's sun goes away: the first-registered rival is the sun again, said once.
    OwnerSun->UnregisterComponent();
    TestTrue(TEXT("(d) with the owner's sun gone, the first-registered rival is the sun"),
             Subsys->FindDirectionalSource() == Rival);
    Subsys->Tick(0.1f);

    Subsys->SetTimeSource(nullptr);
    TestTrue(TEXT("with the owner cleared, the first-registered rule is back"),
             Subsys->FindDirectionalSource() == Rival);
    return true;
}

// ----------------------------------------------------------------------------
// 5 — a URsSunDriverComponent is INERT under an owner: hour changes do not rotate its rig, and it
//     says so once per driver.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceSunDriverIsInertTest,
    "RealisticSensors.Thermal.TimeSource.SunDriverIsInert",
    TestFlags)
bool FRSTimeSourceSunDriverIsInertTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // A light-is-root rig with its own directional source, as RsSunDriverTests builds one.
    AActor* RigActor = Fx.World->SpawnActor<AActor>();
    UDirectionalLightComponent* Light = NewObject<UDirectionalLightComponent>(RigActor);
    Light->Mobility = EComponentMobility::Movable;
    RigActor->SetRootComponent(Light);
    Light->RegisterComponent();
    UThermalObjectComponent* RigSource = NewObject<UThermalObjectComponent>(RigActor);
    RigSource->Shape = EThermalSourceShape::Directional;
    RigSource->Mobility = EComponentMobility::Movable;
    RigSource->SetupAttachment(Light);
    RigActor->AddInstanceComponent(RigSource);
    RigSource->RegisterComponent();
    URsSunDriverComponent* Driver = NewObject<URsSunDriverComponent>(RigActor);
    RigActor->AddInstanceComponent(Driver);
    Driver->RegisterComponent();
    Driver->BindToThermalClock();

    Subsys->SetTimeOfDayHours(14.0f);   // RS owns the clock: the rig follows
    const FRotator At14 = Light->GetComponentRotation();
    TestTrue(TEXT("precondition: without an owner the driver aims the rig (14:00 is not identity)"),
             !At14.Equals(FRotator::ZeroRotator, 1.0f));

    // An owner that aims no sun of its own (GetSun may be null), so no two-suns Error enters here.
    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    // Both owners aim no sun of their own while the rig's source is registered: the solve falls
    // back to the rig's source, said once per owner.
    AddExpectedErrorPlain(FString::Printf(TEXT("%s aims no registered sun"), OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 2);
    // ONCE per owner period however many hour changes it sees; two owner periods below -> 2.
    // ONE AddExpectedError per pattern in a test: the expectations are a set keyed on the
    // pattern, so a second call with the same text REPLACES the first and its count is lost.
    AddExpectedErrorPlain(FString::Printf(TEXT("%s owns the time of day and aims the sun; this RsSunDriver on"),
                                          OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 2);
    Subsys->SetTimeSource(Fake);

    for (float H : { 8.0f, 17.0f })
    {
        Fake->Next.TimeOfDayHours    = H;
        Fake->Next.ContinuousSeconds = 0.0;
        Subsys->Tick(0.1f);
        TestEqual(FString::Printf(TEXT("precondition: the owner moved the clock to %.0f:00"), H),
                  Subsys->GetTimeOfDayHours(), H, 1e-4f);
        const FRotator Now = Light->GetComponentRotation();
        TestTrue(FString::Printf(TEXT("h=%.0f: the driver did not rotate the light (P=%.3f Y=%.3f, was P=%.3f Y=%.3f)"),
                                 H, Now.Pitch, Now.Yaw, At14.Pitch, At14.Yaw),
                 Now.Equals(At14, 0.01f));
    }

    // RS owns the clock again: the driver aims again and its latch re-arms, so a SECOND owner
    // period is reported again — once. Total for this driver: exactly 2 (the count above).
    Subsys->SetTimeSource(nullptr);
    Subsys->SetTimeOfDayHours(10.0f);
    TestFalse(TEXT("with the owner cleared the driver aims the rig again (10:00 differs from 14:00)"),
              Light->GetComponentRotation().Equals(At14, 0.01f));
    const FRotator At10 = Light->GetComponentRotation();
    TSharedRef<FFakeTimeSource> Fake2 = MakeShared<FFakeTimeSource>();
    Subsys->SetTimeSource(Fake2);   // samples once: its 12:00 lands on the clock, the driver is inert
    Fake2->Next.TimeOfDayHours = 18.0f;
    Subsys->Tick(0.1f);
    TestTrue(TEXT("second owner: the driver still rotates nothing"),
             Light->GetComponentRotation().Equals(At10, 0.01f));

    Subsys->SetTimeSource(nullptr);
    Driver->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 5b — a sun driver's BeginPlay seed under an owner is refused, names the DRIVER, takes no
//      claim, and re-seeds NOTHING (no level cold start for an hour the clock never took).
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceDriverSeedRefusedTest,
    "RealisticSensors.Thermal.TimeSource.DriverSeedRefusedReseedsNothing",
    TestFlags)
bool FRSTimeSourceDriverSeedRefusedTest::RunTest(const FString& Parameters)
{
    // A fresh world, so the clock has not been written at runtime by anything but the owner's
    // SetTimeSource snap — the seed must stop at the OWNER, not at "already written".
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // A released level parked at a sentinel no equilibrium lands on: a cold start would move it.
    const FThermalLevelKey Key = TypeKey(TEXT("TimeSourceSeed"));
    Subsys->RegisterLevel(Key, FMaterialThermal(), FVector::ZeroVector);
    FThermalLevel* L = const_cast<FThermalLevel*>(Subsys->GetLevel(Key));
    if (!L) { AddError(TEXT("the level did not register")); return false; }
    L->T_C = 99.0f;
    L->T_deep_C = 99.0f;
    L->bDeepSeeded = true;
    L->LastThermalSeconds = Subsys->GetThermalSeconds();

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Subsys->SetTimeSource(Fake);

    AActor* SeedActor = Fx.World->SpawnActor<AActor>();
    URsSunDriverComponent* Seeder = NewObject<URsSunDriverComponent>(SeedActor);
    Seeder->PreviewHour = 9.0f;
    Seeder->bSeedThermalClockAtBeginPlay = true;
    SeedActor->AddInstanceComponent(Seeder);
    Seeder->RegisterComponent();

    AddExpectedErrorPlain(FString::Printf(TEXT("%s owns the time of day and aims the sun; this RsSunDriver on"),
                                          OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 1);
    // The refusal names the DRIVER (which rig asked), not only the setter.
    AddExpectedErrorPlain(FString::Printf(TEXT("RsSunDriver on '%s': the BeginPlay seed of the clock to 9.000 h "
                                               "(bSeedThermalClockAtBeginPlay) refused: the time of day is owned by %s"),
                                          *SeedActor->GetName(), OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 1);
    const float HourBefore = Subsys->GetTimeOfDayHours();
    // BeginPlay's pair, in BeginPlay's order (AActor::BeginPlay never runs on this world).
    Seeder->BindToThermalClock();
    Seeder->SeedThermalClockFromPreviewHour();

    TestEqual(TEXT("the refused seed left the clock alone"), Subsys->GetTimeOfDayHours(), HourBefore, 1e-6f);
    TestEqual(TEXT("the refused seed cold-started no level (T_C still the sentinel)"), L->T_C, 99.0f, 1e-6f);
    TestFalse(TEXT("the refused seed took no clock claim"), Subsys->ClockSeededBy.IsValid());

    Subsys->SetTimeSource(nullptr);
    Seeder->UnbindFromThermalClock();
    return true;
}

// ----------------------------------------------------------------------------
// 6 — the deep-ground seed samples the OWNER's elevation, 24 hours, and never the driver's —
//     even with an enabled driver in the world whose arc would give a different ground.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceDeepSeedUsesOwnerElevationTest,
    "RealisticSensors.Thermal.TimeSource.DeepSeedUsesOwnerElevation",
    TestFlags)
bool FRSTimeSourceDeepSeedUsesOwnerElevationTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // A diurnal climate with real solar gain, so the sun arc changes the seed by degrees
    // (the ThermalGroundStorageTests profile).
    UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(Fx.World);
    Profile->AirTemperatureMean_C            = 22.0f;
    Profile->AirTemperatureRange_C           = 12.0f;
    Profile->AirTemperaturePeakHour_h        = 15.0f;
    Profile->ClearSkyTemperature_C           = 8.0f;
    Profile->CloudCover_frac                 = 0.0f;
    Profile->SolarBulkGain_C                 = 40.0f;
    Profile->SolarSurfaceGain_C              = 40.0f;
    Profile->ConvectionCoefficient_W_per_m2K = 10.9f;
    Profile->WindVelocity_m_per_s            = FVector::ZeroVector;
    Subsys->DefaultClimateProfile = Profile;

    // A driver with NO light and NO directional source: only its pure arc matters to the seed,
    // and no directional source keeps the live solar term out of it (which also means the world's
    // one [NoSun] Warning fires — expected, and not what this test is about).
    AddExpectedError(TEXT("\\[NoSun\\]"), EAutomationExpectedErrorFlags::Contains, 0);
    AActor* DriverActor = Fx.World->SpawnActor<AActor>();
    URsSunDriverComponent* Driver = NewObject<URsSunDriverComponent>(DriverActor);
    Driver->bEnabled = false;   // (a) first: no driver, no owner
    DriverActor->AddInstanceComponent(Driver);
    Driver->RegisterComponent();

    FThermalLevelKey Key;
    Key.Scope = EThermalLevelScope::Landscape;
    FMaterialThermal Mat;
    Mat.Emissivity               = 0.95f;
    Mat.SolarAbsorptivity        = 0.8f;
    Mat.SkyViewFactor            = 1.0f;
    Mat.ThermalInertia           = EThermalInertia::Slow;
    Mat.GroundThermalInertia_tiu = 1000.0f;
    Subsys->RegisterLevel(Key, Mat, FVector::ZeroVector);

    auto SeededDeep = [&]() -> float
    {
        Subsys->ColdStartLevels();   // re-seeds T_d unconditionally (ADR-0028 decision 4)
        const FThermalLevel* L = Subsys->GetLevel(Key);
        return L ? L->T_deep_C : TNumericLimits<float>::Max();
    };

    // (a) the no-sun reference.
    const float NoSunDeep = SeededDeep();

    // (b) the driver's arc, no owner — the arc must MATTER, or (c) could not tell the two apart.
    Driver->bEnabled = true;
    const float DriverDeep = SeededDeep();
    TestTrue(FString::Printf(TEXT("the driver's arc warms the seed (no sun %.3f, driver %.3f)"), NoSunDeep, DriverDeep),
             DriverDeep > NoSunDeep + 1.0f);

    // (c) an owner whose sun never rises, the driver STILL enabled: the seed is the no-sun one.
    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Subsys->SetTimeSource(Fake);
    const float OwnerNoSunDeep = SeededDeep();
    TestTrue(FString::Printf(TEXT("the seed sampled the owner's elevation (%d calls, need >= 24)"), Fake->ElevationCalls),
             Fake->ElevationCalls >= 24);
    TestEqual(TEXT("an owner whose sun never rises seeds the no-sun ground — the driver's arc is not read"),
              OwnerNoSunDeep, NoSunDeep, 1e-3f);

    // (d) the owner with the driver's own arc gives the driver's ground: the owner's numbers are
    //     used AS elevations, through the same solar term.
    const URsSunDriverComponent* Arc = Driver;
    Fake->ElevationAtHour = [Arc](float H) { return Arc->ElevationDegAtHour(H); };
    TestEqual(TEXT("an owner with the driver's arc seeds the driver's ground"),
              SeededDeep(), DriverDeep, 1e-3f);

    Subsys->SetTimeSource(nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// 7 — clearing the owner hands the clock back: the public setter is refused while it is set and
//     works again after SetTimeSource(nullptr).
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceClearingRestoresRsClockTest,
    "RealisticSensors.Thermal.TimeSource.ClearingRestoresRsClock",
    TestFlags)
bool FRSTimeSourceClearingRestoresRsClockTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(Fx.World);
    Subsys->SetTimeSource(Fake);
    TestTrue(TEXT("GetTimeSource returns the installed owner"), Subsys->GetTimeSource() == &Fake.Get());

    AddExpectedErrorPlain(TEXT("SetTimeOfDayHours refused"), EAutomationExpectedErrorFlags::Contains, 1);
    const float Before = Subsys->GetTimeOfDayHours();
    Subsys->SetTimeOfDayHours(Before + 3.0f);
    TestEqual(TEXT("while owned, the setter moved nothing"), Subsys->GetTimeOfDayHours(), Before, 1e-6f);

    Subsys->SetTimeSource(nullptr);
    TestTrue(TEXT("GetTimeSource is null after clearing"), Subsys->GetTimeSource() == nullptr);
    TestTrue(TEXT("the setter reports success again"), Subsys->SetTimeOfDayHours(7.0f));
    TestEqual(TEXT("...and the clock holds 07:00"), Subsys->GetTimeOfDayHours(), 7.0f, 1e-6f);
    return true;
}

// ----------------------------------------------------------------------------
// 8 — setting an owner puts ITS hour on the clock at once (not at the first Tick), without
//     integrating anything; a non-finite owner hour is ignored with ONE Error.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceSnapsOwnerHourOnSetTest,
    "RealisticSensors.Thermal.TimeSource.SnapsOwnerHourOnSet",
    TestFlags)
bool FRSTimeSourceSnapsOwnerHourOnSetTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    // The span is the advance in FollowOwner only; a project may start its worlds in WorldSeconds.
    RealisticSensorsTests::FScopedOwnerPhysicsClock Clock(*Subsys, EThermalOwnerPhysicsClock::FollowOwner);

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(Fx.World);
    Fake->Next.TimeOfDayHours    = 7.0f;
    Fake->Next.ContinuousSeconds = 0.0;   // the contract's first sample
    const double TS0 = Subsys->GetThermalSeconds();
    Subsys->SetTimeSource(Fake);

    TestEqual(TEXT("SetTimeSource sampled the owner once"), Fake->SampleCalls, 1);
    TestEqual(TEXT("the owner's 07:00 is on the clock before any Tick"), Subsys->GetTimeOfDayHours(), 7.0f, 1e-6f);
    TestEqual(TEXT("...and nothing was integrated"), Subsys->GetThermalSeconds(), TS0, 1e-9);

    // A NaN hour: the clock keeps 07:00, physics still takes the continuous span, ONE Error for
    // two bad ticks.
    AddExpectedErrorPlain(FString::Printf(TEXT("%s returned a non-finite hour"), OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 1);
    Fake->Next.TimeOfDayHours    = std::numeric_limits<float>::quiet_NaN();
    Fake->Next.ContinuousSeconds = 60.0;
    Subsys->Tick(0.1f);
    Subsys->Tick(0.1f);
    TestEqual(TEXT("a non-finite owner hour leaves the clock at its last good hour"),
              Subsys->GetTimeOfDayHours(), 7.0f, 1e-6f);
    TestEqual(TEXT("...while the continuous span still advanced the thermal seconds (2 x 60 s)"),
              Subsys->GetThermalSeconds() - TS0, 120.0, 1e-3);

    Subsys->SetTimeSource(nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// 9 — what a CLIENT sees, through the RPC handlers themselves (USensorApiSubsystem::InvokeMethod):
//     exec_console_command returns the marked refusal in its output; advance_thermal_seconds is
//     -32010 (ThermalClockOwnedElsewhere) naming the owner; get_thermal_inputs reports time_owner,
//     "RS" once cleared.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceRpcSurfacesTheOwnerTest,
    "RealisticSensors.Thermal.TimeSource.RpcSurfacesTheOwner",
    TestFlags)
bool FRSTimeSourceRpcSurfacesTheOwnerTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!Api) { AddError(TEXT("USensorApiSubsystem absent on the test world: nothing can be invoked.")); return false; }

    // exec_console_command's own gate (enabled + a token), set for this world only. InvokeMethod does
    // not check the token: it is what the gate needs to be set, not something the calls send.
    Api->bEnableConsoleExec = true;
    Api->ApiToken           = TEXT("time-source");

    // Something to advance, so the advance cannot fail for an empty registry instead — and the
    // owner's sun registered up front, so resolving that level's inputs never finds a sunless world.
    Subsys->RegisterLevel(TypeKey(TEXT("TimeSourceRpc")), FMaterialThermal(), FVector::ZeroVector);
    UThermalObjectComponent* OwnerSun = MakeDirectionalSource(Fx.World);

    auto Invoke = [&](const TCHAR* Method, const TSharedPtr<FJsonObject>& Params, int32& Code, FString& Msg)
    {
        Code = 0; Msg.Reset();
        return Api->InvokeMethod(Method, Params, Code, Msg);
    };
    auto Command = [](const TCHAR* Line)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("command"), Line);
        return P;
    };

    int32 Code = 0;
    FString Msg;
    TSharedPtr<FJsonObject> R = Invoke(TEXT("get_thermal_inputs"), MakeShared<FJsonObject>(), Code, Msg);
    TestTrue(TEXT("get_thermal_inputs answers"), R.IsValid());
    TestEqual(TEXT("with no owner, time_owner is RS"), R.IsValid() ? R->GetStringField(TEXT("time_owner")) : FString(), FString(TEXT("RS")));

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = OwnerSun;
    Subsys->SetTimeSource(Fake);
    const float Hour0 = Subsys->GetTimeOfDayHours();

    R = Invoke(TEXT("get_thermal_inputs"), MakeShared<FJsonObject>(), Code, Msg);
    TestEqual(TEXT("under an owner, time_owner names it"),
              R.IsValid() ? R->GetStringField(TEXT("time_owner")) : FString(), FString(OwnerName));

    AddExpectedErrorPlain(FString::Printf(TEXT("rs.Thermal.SetTimeOfDay refused: the time of day is owned by %s"), OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(FString::Printf(TEXT("AdvanceSeconds refused: the time of day is owned by %s"), OwnerName),
                          EAutomationExpectedErrorFlags::Contains, 1);

    R = Invoke(TEXT("exec_console_command"), Command(TEXT("rs.Thermal.SetTimeOfDay 5")), Code, Msg);
    const FString SetOut = R.IsValid() ? R->GetStringField(TEXT("output")) : FString();
    TestTrue(FString::Printf(TEXT("exec_console_command carries the marked refusal in its output: '%s'"), *SetOut),
             SetOut.Contains(TEXT("REFUSED:")) && SetOut.Contains(OwnerName));
    TestEqual(TEXT("...and the hour did not move"), Subsys->GetTimeOfDayHours(), Hour0, 1e-6f);

    R = Invoke(TEXT("exec_console_command"), Command(TEXT("rs.Thermal.SetTimeOfDay")), Code, Msg);
    const FString PrintOut = R.IsValid() ? R->GetStringField(TEXT("output")) : FString();
    TestTrue(FString::Printf(TEXT("get_time_of_day's output is no longer empty, and names the owner: '%s'"), *PrintOut),
             PrintOut.Contains(TEXT("TimeOfDay_Hours=")) && PrintOut.Contains(OwnerName));

    TSharedPtr<FJsonObject> Adv = MakeShared<FJsonObject>();
    Adv->SetNumberField(TEXT("seconds"), 60.0);
    R = Invoke(TEXT("advance_thermal_seconds"), Adv, Code, Msg);
    TestFalse(TEXT("advance_thermal_seconds under an owner returns no result"), R.IsValid());
    TestEqual(TEXT("...but -32010: the params are fine, the clock is owned elsewhere"), Code, -32010);
    TestTrue(FString::Printf(TEXT("...whose message names the owner: '%s'"), *Msg), Msg.Contains(OwnerName));

    Subsys->SetTimeSource(nullptr);
    R = Invoke(TEXT("get_thermal_inputs"), MakeShared<FJsonObject>(), Code, Msg);
    TestEqual(TEXT("cleared: time_owner is RS again"),
              R.IsValid() ? R->GetStringField(TEXT("time_owner")) : FString(), FString(TEXT("RS")));
    return true;
}

// ----------------------------------------------------------------------------
// 10 — WITHOUT an owner Tick is what it always was: rate x DeltaTime, fixed steps, the 4-step
//      cap stretching the step, the sub-step remainder carried, the hour moved by the seconds
//      integrated, and a tick that integrated nothing writes NO hour. (No other test calls
//      Tick directly; the owner path's refactor shares this machinery.)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceNoOwnerTickUnchangedTest,
    "RealisticSensors.Thermal.TimeSource.NoOwnerTickUnchanged",
    TestFlags)
bool FRSTimeSourceNoOwnerTickUnchangedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const float Step = Subsys->FixedStep_s;
    const float Hour0 = Subsys->GetTimeOfDayHours();
    const double TS0 = Subsys->GetThermalSeconds();

    // Rate 0: frozen — nothing moves, and the clock is not even WRITTEN.
    Subsys->TimeOfDayRate_hours_per_sec = 0.0f;
    Subsys->Tick(0.5f);
    TestEqual(TEXT("rate 0: ThermalSeconds frozen"), Subsys->GetThermalSeconds(), TS0, 1e-12);
    TestFalse(TEXT("rate 0: the clock was not written"), Subsys->bClockWrittenAtRuntime);

    // A tick too short for one step: accumulates, integrates nothing, writes no hour.
    Subsys->TimeOfDayRate_hours_per_sec = 1.0f / 3600.0f;   // 1x
    Subsys->Tick(Step * 0.5f);
    TestEqual(TEXT("under one step: ThermalSeconds unchanged"), Subsys->GetThermalSeconds(), TS0, 1e-12);
    TestFalse(TEXT("under one step: the clock was not written (a BeginPlay seed may still run)"),
              Subsys->bClockWrittenAtRuntime);

    // Rate 0 DISCARDS a carried partial step (the accumulator is reset, not paused): resumed, another
    // half step is still under one step — and the half step is carried again for the cap case below.
    Subsys->TimeOfDayRate_hours_per_sec = 0.0f;
    Subsys->Tick(0.5f);
    Subsys->TimeOfDayRate_hours_per_sec = 1.0f / 3600.0f;
    Subsys->Tick(Step * 0.5f);
    TestEqual(TEXT("rate 0 discarded the carried half step"), Subsys->GetThermalSeconds(), TS0, 1e-12);

    // Over the 4-step cap at 100x: 0.5 s x 100 = 50 s (+ the half step carried) in 4 stretched steps.
    Subsys->TimeOfDayRate_hours_per_sec = 100.0f / 3600.0f;
    const float Accum = Step * 0.5f + 0.5f * 100.0f;
    Subsys->Tick(0.5f);
    const double Expected = (double)(4 * (Accum / 4.0f));
    TestEqual(TEXT("over the cap: ThermalSeconds advanced by the whole accumulated span"),
              Subsys->GetThermalSeconds() - TS0, Expected, 1e-4);
    TestEqual(TEXT("...and the hour by the same seconds / 3600"),
              Subsys->GetTimeOfDayHours(), Hour0 + (float)Expected / 3600.0f, 1e-5f);

    // Under the cap: whole FixedStep_s steps, the remainder carried to the next tick.
    const double TS1 = Subsys->GetThermalSeconds();
    Subsys->TimeOfDayRate_hours_per_sec = 1.0f / 3600.0f;
    Subsys->Tick(Step * 2.5f);
    TestEqual(TEXT("under the cap: exactly two FixedStep_s steps"),
              Subsys->GetThermalSeconds() - TS1, (double)(2.0f * Step), 1e-6);
    return true;
}

// ----------------------------------------------------------------------------
// 11 — the owner-physics clock is an OPTION. By default (FollowOwner) an owner whose
//      day is frozen (ContinuousSeconds 0 every sample) freezes the thermal physics too, however
//      much world time passes and whatever RS's rate says; the hour is the owner's.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceOwnerRateZeroFreezesByDefaultTest,
    "RealisticSensors.Thermal.TimeSource.OwnerRateZeroFreezesByDefault",
    TestFlags)
bool FRSTimeSourceOwnerRateZeroFreezesByDefaultTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    // "By default" is the CLASS default — not the value this project's DefaultGame.ini starts a
    // world with (the option is Config). The test names the class default and runs under it.
    TestEqual(TEXT("the class default of the owner physics clock is FollowOwner"),
              FString(UThermalWorldSubsystem::OwnerPhysicsClockName(UThermalWorldSubsystem::DefaultOwnerPhysicsClock)),
              FString(TEXT("follow_owner")));
    RealisticSensorsTests::FScopedOwnerPhysicsClock Clock(*Subsys, UThermalWorldSubsystem::DefaultOwnerPhysicsClock);

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(Fx.World);
    Fake->Next.TimeOfDayHours    = 10.0f;
    Fake->Next.ContinuousSeconds = 0.0;
    Subsys->SetTimeSource(Fake);

    // A running RS rate, so a tick that fell back to rate x DeltaTime would integrate 50 s a tick.
    Subsys->TimeOfDayRate_hours_per_sec = 100.0f / 3600.0f;
    const double TS0 = Subsys->GetThermalSeconds();
    for (int32 i = 0; i < 3; ++i) { Subsys->Tick(0.5f); }

    TestEqual(TEXT("a frozen owner day froze the physics: ThermalSeconds did not move over 1.5 world seconds"),
              Subsys->GetThermalSeconds(), TS0, 1e-12);
    TestEqual(TEXT("the hour is the owner's 10:00"), Subsys->GetTimeOfDayHours(), 10.0f, 1e-4f);

    Subsys->SetTimeSource(nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// 12 — the other value: WorldSeconds. The hour still follows the owner (a jump still
//      snaps), but physics advances by the tick's plain world DeltaTime — not the owner's
//      ContinuousSeconds, and not DeltaTime x RS's rate: SetTimeOfDayRate is refused under an owner
//      and the thermal host project's DefaultGame.ini sets the rate to 0, so a rate-scaled mode would stay frozen with
//      no way to unfreeze it. Owner confirmed 2026-10-01.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceWorldSecondsModeRunsWhileOwnerFrozenTest,
    "RealisticSensors.Thermal.TimeSource.WorldSecondsModeRunsWhileOwnerFrozen",
    TestFlags)
bool FRSTimeSourceWorldSecondsModeRunsWhileOwnerFrozenTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    const float Step = Subsys->FixedStep_s;
    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(Fx.World);
    Fake->Next.TimeOfDayHours    = 10.0f;
    Fake->Next.ContinuousSeconds = 0.0;
    Subsys->SetTimeSource(Fake);
    Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);
    TestEqual(TEXT("the setter took"), OwnerClockName(*Subsys), FString(TEXT("world_seconds")));

    // RS's rate 0: a mode that multiplied by it would integrate nothing.
    Subsys->TimeOfDayRate_hours_per_sec = 0.0f;
    const double TS0 = Subsys->GetThermalSeconds();
    Subsys->Tick(0.5f);   // over the 4-step cap: stretched, all of it integrated
    Subsys->Tick(0.5f);
    TestEqual(TEXT("frozen owner, rate 0: ThermalSeconds advanced by the 1.0 world second"),
              Subsys->GetThermalSeconds() - TS0, 1.0, 1e-3);
    TestEqual(TEXT("...while the hour stayed the owner's 10:00"), Subsys->GetTimeOfDayHours(), 10.0f, 1e-4f);

    // Under the cap: whole FixedStep_s steps, so the sum is exact to within one step.
    const double TS1 = Subsys->GetThermalSeconds();
    for (int32 i = 0; i < 5; ++i) { Subsys->Tick(0.1f); }
    TestEqual(TEXT("5 x 0.1 s ticks: ThermalSeconds advanced by 0.5 s within one FixedStep_s"),
              Subsys->GetThermalSeconds() - TS1, 0.5, (double)Step);

    // RS's rate is not a multiplier here either: 100x would be 50 s.
    Subsys->TimeOfDayRate_hours_per_sec = 100.0f / 3600.0f;
    const double TS2 = Subsys->GetThermalSeconds();
    Subsys->Tick(0.5f);
    TestEqual(TEXT("at RS rate 100x: +0.5 s (world seconds), not 50 s"),
              Subsys->GetThermalSeconds() - TS2, 0.5, (double)Step);

    // The owner's continuous span is not read in this mode.
    const double TS3 = Subsys->GetThermalSeconds();
    Fake->Next.TimeOfDayHours    = 10.25f;
    Fake->Next.ContinuousSeconds = 60.0;
    Subsys->Tick(0.5f);
    TestEqual(TEXT("an owner span of 60 s is not read: +0.5 s"),
              Subsys->GetThermalSeconds() - TS3, 0.5, (double)Step);
    TestEqual(TEXT("...and the hour is the owner's 10:15"), Subsys->GetTimeOfDayHours(), 10.25f, 1e-4f);

    // A JUMP still snaps the hour and marches nothing across it: only this tick's world seconds.
    const double TS4 = Subsys->GetThermalSeconds();
    Fake->Next.TimeOfDayHours    = 16.0f;
    Fake->Next.ContinuousSeconds = 0.0;
    Subsys->Tick(0.5f);
    TestEqual(TEXT("the jump snapped the hour to the owner's 16:00"), Subsys->GetTimeOfDayHours(), 16.0f, 1e-4f);
    TestEqual(TEXT("...and physics advanced by this tick's 0.5 s only, nothing across the 5.75 h gap"),
              Subsys->GetThermalSeconds() - TS4, 0.5, (double)Step);

    Subsys->SetTimeSource(nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// 13 — guard: in WorldSeconds mode a malformed or non-positive DeltaTime adds nothing
//      (a NaN would poison the accumulator for good, an infinity overflow the step count), and a
//      good tick afterwards still advances by exactly its world seconds.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceWorldSecondsGuardsDeltaTimeTest,
    "RealisticSensors.Thermal.TimeSource.WorldSecondsGuardsDeltaTime",
    TestFlags)
bool FRSTimeSourceWorldSecondsGuardsDeltaTimeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(Fx.World);
    Fake->Next.TimeOfDayHours    = 9.0f;
    Fake->Next.ContinuousSeconds = 0.0;
    Subsys->SetTimeSource(Fake);
    Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);

    const double TS0 = Subsys->GetThermalSeconds();
    Subsys->Tick(std::numeric_limits<float>::quiet_NaN());
    Subsys->Tick(-1.0f);
    Subsys->Tick(std::numeric_limits<float>::infinity());
    Subsys->Tick(0.0f);
    TestEqual(TEXT("NaN, -1, +Inf and 0 s ticks added nothing"), Subsys->GetThermalSeconds(), TS0, 1e-12);
    TestEqual(TEXT("...and the hour still followed the owner"), Subsys->GetTimeOfDayHours(), 9.0f, 1e-4f);

    Subsys->Tick(0.5f);
    TestEqual(TEXT("a good tick afterwards advances by its 0.5 s: the accumulator was not poisoned"),
              Subsys->GetThermalSeconds() - TS0, 0.5, 1e-3);

    Subsys->SetTimeSource(nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// 14 — what a CLIENT sees: `rs.Thermal.OwnerPhysicsClock` prints and sets the option
//      (never refused under an owner — it is not a clock writer; an unknown value is an ERROR
//      reply that changes nothing), and get_thermal_inputs reports `owner_physics_clock`.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceOwnerPhysicsClockSurfacesTest,
    "RealisticSensors.Thermal.TimeSource.OwnerPhysicsClockSurfaces",
    TestFlags)
bool FRSTimeSourceOwnerPhysicsClockSurfacesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!Api) { AddError(TEXT("USensorApiSubsystem absent on the test world: nothing can be invoked.")); return false; }
    // The surfaces are read in one mode and again after the console set the other: start in the first.
    RealisticSensorsTests::FScopedOwnerPhysicsClock Clock(*Subsys, EThermalOwnerPhysicsClock::FollowOwner);

    Subsys->RegisterLevel(TypeKey(TEXT("OwnerPhysicsClockRpc")), FMaterialThermal(), FVector::ZeroVector);
    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(Fx.World);
    Subsys->SetTimeSource(Fake);

    auto ReadField = [&]()
    {
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("get_thermal_inputs"), MakeShared<FJsonObject>(), Code, Msg);
        FString Value;
        return (R.IsValid() && R->TryGetStringField(TEXT("owner_physics_clock"), Value)) ? Value : FString(TEXT("(absent)"));
    };

    TestEqual(TEXT("get_thermal_inputs reports owner_physics_clock = follow_owner"),
              ReadField(), FString(TEXT("follow_owner")));

    const FString Print = RunConsole(Fx.World, TEXT("rs.Thermal.OwnerPhysicsClock"));
    TestTrue(FString::Printf(TEXT("no args prints the option on the output device: '%s'"), *Print),
             Print.Contains(TEXT("follow_owner")));

    const FString Set = RunConsole(Fx.World, TEXT("rs.Thermal.OwnerPhysicsClock world_seconds"));
    TestFalse(FString::Printf(TEXT("setting it under an owner is not refused: '%s'"), *Set), Set.Contains(TEXT("REFUSED:")));
    TestEqual(TEXT("the console set it"), OwnerClockName(*Subsys), FString(TEXT("world_seconds")));
    TestTrue(FString::Printf(TEXT("...and says so: '%s'"), *Set), Set.Contains(TEXT("world_seconds")));
    TestEqual(TEXT("get_thermal_inputs reports world_seconds"), ReadField(), FString(TEXT("world_seconds")));

    const FString Bad = RunConsole(Fx.World, TEXT("rs.Thermal.OwnerPhysicsClock sometimes"));
    TestTrue(FString::Printf(TEXT("an unknown value is an ERROR reply naming the accepted ones: '%s'"), *Bad),
             Bad.Contains(TEXT("ERROR")) && Bad.Contains(TEXT("follow_owner")) && Bad.Contains(TEXT("world_seconds")));
    TestEqual(TEXT("...and changes nothing"), OwnerClockName(*Subsys), FString(TEXT("world_seconds")));

    Subsys->SetTimeSource(nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// 15 — with NO owner the option is inert. WorldSeconds set, RS's own clock still runs
//      on rate x 3600 x dt, and rate 0 still freezes — exactly as under the default.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceNoOwnerWorldSecondsIsInertTest,
    "RealisticSensors.Thermal.TimeSource.NoOwnerWorldSecondsIsInert",
    TestFlags)
bool FRSTimeSourceNoOwnerWorldSecondsIsInertTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }
    Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);

    const double TS0 = Subsys->GetThermalSeconds();
    const float Hour0 = Subsys->GetTimeOfDayHours();
    Subsys->TimeOfDayRate_hours_per_sec = 0.0f;
    Subsys->Tick(0.5f);
    TestEqual(TEXT("no owner, WorldSeconds set, rate 0: ThermalSeconds frozen"), Subsys->GetThermalSeconds(), TS0, 1e-12);
    TestEqual(TEXT("...and the hour too"), Subsys->GetTimeOfDayHours(), Hour0, 1e-6f);

    // 10x over the 4-step cap: 0.5 s x 10 = 5 s, all integrated (stretched steps).
    Subsys->TimeOfDayRate_hours_per_sec = 10.0f / 3600.0f;
    Subsys->Tick(0.5f);
    TestEqual(TEXT("no owner, WorldSeconds set, 10x: ThermalSeconds advanced by rate x 3600 x dt = 5 s, not 0.5 s"),
              Subsys->GetThermalSeconds() - TS0, 5.0, 1e-3);
    TestEqual(TEXT("...and the hour by the same 5 s / 3600"), Subsys->GetTimeOfDayHours(), Hour0 + 5.0f / 3600.0f, 1e-5f);
    return true;
}

// ----------------------------------------------------------------------------
// 16 — switching WorldSeconds -> FollowOwner restores the owner-span behaviour, through
//      the C++ setter and through the console `follow_owner`.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceSwitchBackRestoresOwnerSpanTest,
    "RealisticSensors.Thermal.TimeSource.SwitchBackRestoresOwnerSpan",
    TestFlags)
bool FRSTimeSourceSwitchBackRestoresOwnerSpanTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys) { return false; }

    TSharedRef<FFakeTimeSource> Fake = MakeShared<FFakeTimeSource>();
    Fake->Sun = MakeDirectionalSource(Fx.World);
    Fake->Next.TimeOfDayHours    = 11.0f;
    Fake->Next.ContinuousSeconds = 0.0;
    Subsys->SetTimeSource(Fake);

    // Each round: WorldSeconds runs on DeltaTime; switched back, a frozen owner freezes and a 2 s span
    // is exactly 2 s whatever DeltaTime says.
    auto Round = [&](const TCHAR* How, TFunctionRef<void()> SwitchBack)
    {
        Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);
        Fake->Next.ContinuousSeconds = 0.0;
        const double A = Subsys->GetThermalSeconds();
        Subsys->Tick(0.5f);
        TestEqual(FString::Printf(TEXT("%s: precondition, WorldSeconds ran +0.5 s"), How), Subsys->GetThermalSeconds() - A, 0.5, 1e-3);

        SwitchBack();
        TestEqual(FString::Printf(TEXT("%s: the mode is follow_owner again"), How), OwnerClockName(*Subsys), FString(TEXT("follow_owner")));
        const double B = Subsys->GetThermalSeconds();
        Subsys->Tick(0.5f);
        TestEqual(FString::Printf(TEXT("%s: a frozen owner freezes physics again"), How), Subsys->GetThermalSeconds(), B, 1e-12);
        Fake->Next.ContinuousSeconds = 2.0;
        Subsys->Tick(0.5f);
        TestEqual(FString::Printf(TEXT("%s: the owner's 2 s span is the advance, not the 0.5 s tick"), How),
                  Subsys->GetThermalSeconds() - B, 2.0, 1e-3);
        TestEqual(FString::Printf(TEXT("%s: the hour is the owner's"), How), Subsys->GetTimeOfDayHours(), 11.0f, 1e-4f);
    };
    Round(TEXT("C++ setter"), [&]() { Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::FollowOwner); });
    Round(TEXT("console"), [&]()
    {
        const FString Reply = RunConsole(Fx.World, TEXT("rs.Thermal.OwnerPhysicsClock follow_owner"));
        TestTrue(FString::Printf(TEXT("console: the reply names follow_owner: '%s'"), *Reply), Reply.Contains(TEXT("-> follow_owner")));
    });

    // Extra arguments are the ERROR / unchanged path, even when the first one is valid.
    Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);
    const FString Extra = RunConsole(Fx.World, TEXT("rs.Thermal.OwnerPhysicsClock follow_owner now"));
    TestTrue(FString::Printf(TEXT("two arguments: an ERROR reply: '%s'"), *Extra), Extra.Contains(TEXT("ERROR")));
    TestEqual(TEXT("...and nothing changed"), OwnerClockName(*Subsys), FString(TEXT("world_seconds")));

    Subsys->SetTimeSource(nullptr);
    return true;
}

// ----------------------------------------------------------------------------
// 17 — the per-frame `thermal_stats.owner_physics_clock` is the value the frame was
//      CAPTURED under (PrepareCapture's copy), not the live value when it is computed and delivered.
//      The capture passes need a renderer; PrepareCapture and the copy -> metadata path do not.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceOwnerPhysicsClockPerFrameTest,
    "RealisticSensors.Thermal.TimeSource.OwnerPhysicsClockPerFrame",
    TestFlags)
bool FRSTimeSourceOwnerPhysicsClockPerFrameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    if (!Subsys || !Fx.HostActor) { AddError(TEXT("no fixture")); return false; }
    AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
    UTestQueuedThermalSensor* Sensor = NewObject<UTestQueuedThermalSensor>(Fx.HostActor);
    FSensorTimingInfo T7;
    T7.FrameNumber = 7;
    Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);
    const FThermalFrameSettings Copy7 = Sensor->MakeOwnCopy(T7);
    FSensorTimingInfo T8;
    T8.FrameNumber = 8;
    Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::FollowOwner);
    const FThermalFrameSettings Copy8 = Sensor->MakeOwnCopy(T8);

    // Both are computed AFTER the switch back, frame 7 first.
    const FString J7 = RealisticSensorsTests::DeliveredThermalMetadata(*Sensor, T7, [&Copy7](FThermalFrameSettings& C) { C = Copy7; });
    TestTrue(FString::Printf(TEXT("frame 7 (captured under WorldSeconds) says world_seconds: %s"), *J7.Right(200)),
             J7.Contains(TEXT("\"owner_physics_clock\":\"world_seconds\"")));
    const FString J8 = RealisticSensorsTests::DeliveredThermalMetadata(*Sensor, T8, [&Copy8](FThermalFrameSettings& C) { C = Copy8; });
    TestTrue(FString::Printf(TEXT("frame 8 (captured under FollowOwner) says follow_owner: %s"), *J8.Right(200)),
             J8.Contains(TEXT("\"owner_physics_clock\":\"follow_owner\"")));
    return true;
}

// ----------------------------------------------------------------------------
// 18 — a CHANGE of the option while a recording session is active is a Warning (the
//      session's sensor_config.json keeps its opening value); the same value again, or a change
//      with no session, is not.
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTimeSourceOwnerPhysicsClockMidSessionWarnsTest,
    "RealisticSensors.Thermal.TimeSource.OwnerPhysicsClockMidSessionWarns",
    TestFlags)
bool FRSTimeSourceOwnerPhysicsClockMidSessionWarnsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = GetThermalSubsystemOrFail(*this, Fx.World);
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!Subsys || !WS) { AddError(TEXT("no fixture")); return false; }
    // The one Warning below is the CHANGE follow_owner -> world_seconds: start from follow_owner,
    // before the session (the guard's own two writes are outside it, so they warn of nothing).
    RealisticSensorsTests::FScopedOwnerPhysicsClock Clock(*Subsys, EThermalOwnerPhysicsClock::FollowOwner);

    // Exactly ONE across everything below.
    AddExpectedErrorPlain(TEXT("owner physics clock changed follow_owner -> world_seconds while a recording session is active"),
                          EAutomationExpectedErrorFlags::Contains, 1);

    if (!TestTrue(TEXT("a manual session starts"),
            WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("OwnerClockMidSession"), TEXT("RealisticSensorsTests"))))
    {
        return false;
    }
    Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);   // the one Warning
    Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);   // no change: none
    WS->StopRecording();
    Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::FollowOwner);    // no session: none
    Subsys->SetOwnerPhysicsClock(EThermalOwnerPhysicsClock::WorldSeconds);   // no session: none
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
