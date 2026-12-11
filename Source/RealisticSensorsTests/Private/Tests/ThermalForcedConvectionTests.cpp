// ThermalForcedConvectionTests.cpp — the per-object forced-convection multiplier
// (UThermalObjectComponent::ForcedConvectionMultiplier -> FThermalEqInputs::ForcedConvectionMultiplier).
//
// PURPOSE
// The forced part of convection is a turbulent-flat-plate fit, K·|v_rel|^0.8. A body's shape
// changes how much heat a given air speed carries off, and the component says so with one
// multiplier M on that term only:
//
//     h_c = h_natural + M · K · |v_rel|^0.8
//
//   Thermal.ForcedConvectionMultiplier   (a) the pure equilibrium: 1 is the model without the
//                                        input; M scales exactly the forced term (M at speed v is
//                                        M = 1 at v·M^1.25; M = 0 is still air; a negative M is 0
//                                        and one that is not finite is 1); it does nothing
//                                        in still air; more of it pulls a self-heating body down
//                                        toward the air and a sky-cooled one up toward it.
//                                        (b) a component in a windy world: the default resolves 1
//                                        and the plain coefficient, 2 doubles the forced part of
//                                        the reported h_c and holds a sky-cooled body nearer the
//                                        air, a negative value reads as 0, a level always
//                                        resolves 1.
//                                        (c) the solver, both dynamics modes, same wind: a Tier-1
//                                        body colder than the air warms further with M = 2, a
//                                        Tier-2 self-heating body hotter than the air cools further.
//
// NOTE: no body here is told apart by the SUN, on purpose. The Tier-1 blend carries the solar rise
// as a temperature (FThermalEqInputs::DeltaSolarC), not as a flux over the exchange coefficient,
// so h_c — and with it this multiplier — does not move a body's solar rise. What it moves is the
// pull of the sky against the air, the rise from a body's own heat and how fast the body follows.
//
// The absolute numbers of the unchanged model are pinned elsewhere and must not move:
// ThermalEquilibriumGoldenTests.cpp (S1-S7) and the two byte-for-byte output references.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.ForcedConvectionMultiplier; Quit"

#include "Misc/AutomationTest.h"
#include <limits>
#include "../TestWorldHelpers.h"
#include "Thermal/ThermalLevelKeys.h"   // MakeTypeKey
#include "Control/ThermalEnvironment.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "GameFramework/Actor.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Thermal/ThermalLevelRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    uint32 BitsOf(float F)
    {
        uint32 U = 0;
        FMemory::Memcpy(&U, &F, sizeof(U));
        return U;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalForcedConvectionMultiplierTest,
    "RealisticSensors.Thermal.ForcedConvectionMultiplier",
    TestFlags)
bool FRSThermalForcedConvectionMultiplierTest::RunTest(const FString& Parameters)
{
    // ---- (a) the pure equilibrium ------------------------------------------------------------
    {
        // A self-heating body (200 W over 1 m²) in a 5 m/s wind, sky at air temperature so only
        // convection differs.
        FThermalEqInputs Hot;
        Hot.TSelfC = 30.0f;
        Hot.AirC = 25.0f;
        Hot.SkyC = 25.0f;
        Hot.HcNaturalWPerM2K = 4.0f;
        Hot.VRelMps = 5.0f;
        Hot.QGenW = 200.0f;
        Hot.ASurfM2 = 1.0f;

        TestTrue(TEXT("the struct default is exactly 1"), BitsOf(FThermalEqInputs().ForcedConvectionMultiplier) == BitsOf(1.0f));

        float TauOne = 0.0f, TauTwo = 0.0f;
        const float TOne = ComputeEquilibrium_C(Hot, &TauOne);
        FThermalEqInputs Two = Hot;
        Two.ForcedConvectionMultiplier = 2.0f;
        const float TTwo = ComputeEquilibrium_C(Two, &TauTwo);

        TestTrue(FString::Printf(TEXT("a self-heating body: more forced convection is cooler, and still above the air "
                                      "(M=1 %.4f, M=2 %.4f, air 25)"), TOne, TTwo),
            TTwo < TOne - 0.5f && TTwo > Hot.AirC);
        TestTrue(FString::Printf(TEXT("...and exchanges faster: the tau scale shrinks (M=1 %.4f, M=2 %.4f)"), TauOne, TauTwo),
            TauTwo < TauOne);

        // M scales EXACTLY the forced term: M·K·v^0.8 == K·(v·M^1.25)^0.8.
        FThermalEqInputs Faster = Hot;
        Faster.VRelMps = Hot.VRelMps * FMath::Pow(2.0f, 1.25f);
        TestEqual(TEXT("M=2 at 5 m/s is M=1 at 5·2^1.25 m/s"), TTwo, ComputeEquilibrium_C(Faster), 1e-3f);

        // M = 0 removes the forced term: the same wind, the still-air answer — bit for bit.
        FThermalEqInputs None = Hot;
        None.ForcedConvectionMultiplier = 0.0f;
        FThermalEqInputs Still = Hot;
        Still.VRelMps = 0.0f;
        const float TStill = ComputeEquilibrium_C(Still);
        TestTrue(TEXT("M=0 in wind is still air"), BitsOf(ComputeEquilibrium_C(None)) == BitsOf(TStill));

        // A value written straight into the field that is no multiplier at all: the pure function
        // sanitises it itself (the resolver is not the only writer). Negative is no forced term;
        // not finite is the fit as it stands.
        FThermalEqInputs Negative = Hot;
        Negative.ForcedConvectionMultiplier = -2.0f;
        TestTrue(TEXT("a negative M is M=0, never a negative coefficient"), BitsOf(ComputeEquilibrium_C(Negative)) == BitsOf(TStill));
        for (const float NotFinite : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                                       -std::numeric_limits<float>::infinity() })
        {
            FThermalEqInputs Bad = Hot;
            Bad.ForcedConvectionMultiplier = NotFinite;
            const float TBad = ComputeEquilibrium_C(Bad);
            TestTrue(FString::Printf(TEXT("an M that is not finite (%f) is M=1 (T_eq %f, M=1 gives %f)"), NotFinite, TBad, TOne),
                BitsOf(TBad) == BitsOf(TOne));
        }
        TestTrue(TEXT("the sanitiser leaves 1 and 2 alone"),
            BitsOf(RS::Thermal::SanitizeForcedConvectionMultiplier(1.0f)) == BitsOf(1.0f)
            && BitsOf(RS::Thermal::SanitizeForcedConvectionMultiplier(2.0f)) == BitsOf(2.0f));

        // In still air the multiplier multiplies nothing.
        FThermalEqInputs StillTwo = Still;
        StillTwo.ForcedConvectionMultiplier = 2.0f;
        TestTrue(TEXT("in still air M=2 changes nothing"), BitsOf(ComputeEquilibrium_C(StillTwo)) == BitsOf(TStill));

        // The other direction: a body the cold sky holds BELOW the air is pulled UP toward it.
        FThermalEqInputs Cold = Hot;
        Cold.QGenW = 0.0f;
        Cold.SkyC = -20.0f;
        Cold.TSelfC = 20.0f;
        FThermalEqInputs ColdTwo = Cold;
        ColdTwo.ForcedConvectionMultiplier = 2.0f;
        const float TCold = ComputeEquilibrium_C(Cold);
        const float TColdTwo = ComputeEquilibrium_C(ColdTwo);
        TestTrue(FString::Printf(TEXT("a sky-cooled body: more forced convection is warmer, and still below the air "
                                      "(M=1 %.4f, M=2 %.4f, air 25)"), TCold, TColdTwo),
            TCold < Cold.AirC && TColdTwo > TCold + 0.2f && TColdTwo < Cold.AirC);
    }

    // ---- (b) a component in a windy world ----------------------------------------------------
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys)
    {
        AddError(TEXT("UThermalWorldSubsystem not present on the transient test world."));
        return false;
    }

    const float Wind = 5.0f;
    UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(Fx.World);
    Profile->AirTemperatureMean_C            = 20.0f;
    Profile->AirTemperatureRange_C           = 0.0f;
    Profile->CloudCover_frac                 = 0.0f;
    Profile->SolarBulkGain_C                 = 40.0f;
    Profile->SolarSurfaceGain_C              = 40.0f;
    Profile->ConvectionCoefficient_W_per_m2K = 4.0f;
    Profile->WindVelocity_m_per_s            = FVector(Wind, 0.0f, 0.0f);   // m/s
    Subsys->DefaultClimateProfile = Profile;

    // A sun, as every thermal world has (without one the resolver warns); it adds the same rise
    // to every body below.
    AActor* SunActor = Fx.World->SpawnActor<AActor>();
    UThermalObjectComponent* Sun = NewObject<UThermalObjectComponent>(SunActor);
    Sun->Shape         = EThermalSourceShape::Directional;
    Sun->Temperature_C = 5500.0f;
    Sun->bSkipDynamics = true;
    SunActor->AddInstanceComponent(Sun);
    Sun->RegisterComponent();
    Sun->SetWorldRotation(FRotator(-90.0f, 0.0f, 0.0f));   // "toward the sun" = +Z (ThermalInputsRpcTests)
    TestTrue(TEXT("the test sun is above the horizon"), Subsys->GetSolarElevationFactor() > 0.0f);

    // Identical bodies, a kilometre apart (no mutual radiation worth the name).
    // NOTE: the position is set on the COMPONENT: a plain AActor has no root component, so its own
    // location cannot be set and an instance component does not follow it.
    int32 Spawned = 0;
    auto SpawnBody = [&](float Multiplier, bool bSetMultiplier, EThermalDynamicsMode Mode, float HeatW)
    {
        AActor* Host = Fx.World->SpawnActor<AActor>();
        UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(Host);
        C->Shape                = EThermalSourceShape::Sphere;
        C->ShapeExtent          = 40.0f;
        C->Temperature_C        = 20.0f;
        C->Emissivity           = 0.9f;
        C->SolarAbsorptivity    = 0.2f;
        C->HeatGenerationRate_W = HeatW;
        C->ThermalInertia       = EThermalInertia::Fast;
        C->DynamicsMode         = Mode;
        if (bSetMultiplier) { C->ForcedConvectionMultiplier = Multiplier; }
        Host->AddInstanceComponent(C);
        C->RegisterComponent();
        C->SetWorldLocation(FVector(100000.0f * static_cast<float>(++Spawned), 0.0f, 0.0f));
        return C;
    };
    // Tier 1 (relaxation): under an open, clear sky colder than the air. The coefficient decides
    // how far the sky pulls the body below what the air alone would hold it at.
    UThermalObjectComponent* Plain    = SpawnBody(1.0f, /*bSetMultiplier*/ false, EThermalDynamicsMode::Tier1Relaxation, 0.0f);
    UThermalObjectComponent* Finned   = SpawnBody(2.0f, true, EThermalDynamicsMode::Tier1Relaxation, 0.0f);
    UThermalObjectComponent* Negative = SpawnBody(-3.0f, true, EThermalDynamicsMode::Tier1Relaxation, 0.0f);

    TestTrue(TEXT("the component default is exactly 1"),
        BitsOf(GetDefault<UThermalObjectComponent>()->ForcedConvectionMultiplier) == BitsOf(1.0f));

    auto Resolve = [&](UThermalObjectComponent* C, FThermalInputsProvenance& OutProv)
    {
        return Subsys->ResolveComponentInputs(C, Subsys->GetEnvironmentAt(C->GetComponentLocation()), &OutProv);
    };
    TestTrue(TEXT("the bodies stand apart"), FVector::Dist(Plain->GetComponentLocation(), Finned->GetComponentLocation()) > 50000.0);
    FThermalInputsProvenance PlainProv, FinnedProv, NegativeProv;
    const FThermalEqInputs PlainIn = Resolve(Plain, PlainProv);
    const FThermalEqInputs FinnedIn = Resolve(Finned, FinnedProv);
    const FThermalEqInputs NegativeIn = Resolve(Negative, NegativeProv);

    if (!TestEqual(TEXT("the bodies stand in the profile's 5 m/s wind"), PlainIn.VRelMps, Wind, 1e-4f)
        || !TestTrue(FString::Printf(TEXT("...under a sky colder than the air that they see (sky %.2f, air %.2f, F_sky %.2f)"),
                PlainIn.SkyC, PlainIn.AirC, PlainIn.FSky), PlainIn.SkyC < PlainIn.AirC - 5.0f && PlainIn.FSky > 0.5f))
    {
        return false;   // no wind, or no cold sky: nothing below could tell the multipliers apart
    }
    const float Forced = GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8 * FMath::Pow(PlainIn.VRelMps, 0.8f);
    TestTrue(TEXT("a component that authors nothing resolves exactly 1"), BitsOf(PlainIn.ForcedConvectionMultiplier) == BitsOf(1.0f));
    TestEqual(TEXT("...and the plain coefficient h_natural + K·v^0.8"), PlainProv.Hc_W_per_m2K, PlainIn.HcNaturalWPerM2K + Forced, 1e-4f);
    TestEqual(TEXT("M=2 reaches the inputs"), FinnedIn.ForcedConvectionMultiplier, 2.0f);
    TestEqual(TEXT("...and doubles the FORCED part of the reported coefficient only"),
        FinnedProv.Hc_W_per_m2K, FinnedIn.HcNaturalWPerM2K + 2.0f * Forced, 1e-4f);
    TestEqual(TEXT("a negative multiplier reads as 0"), NegativeIn.ForcedConvectionMultiplier, 0.0f);
    {
        // ...and one that is not finite as 1 — on the wire as in the blend.
        const float Authored = Negative->ForcedConvectionMultiplier;
        Negative->ForcedConvectionMultiplier = std::numeric_limits<float>::quiet_NaN();
        FThermalInputsProvenance NanProv;
        TestTrue(TEXT("a NaN multiplier resolves exactly 1"), BitsOf(Resolve(Negative, NanProv).ForcedConvectionMultiplier) == BitsOf(1.0f));
        TestEqual(TEXT("...and the plain coefficient"), NanProv.Hc_W_per_m2K, PlainProv.Hc_W_per_m2K, 1e-4f);
        Negative->ForcedConvectionMultiplier = Authored;
    }
    TestEqual(TEXT("...the still-air coefficient"), NegativeProv.Hc_W_per_m2K, NegativeIn.HcNaturalWPerM2K, 1e-4f);

    // The wind-exposed equilibrium moves TOWARD THE AIR with M: the same solar rise, less sky.
    const float PlainEq = ComputeEquilibrium_C(PlainIn);
    const float FinnedEq = ComputeEquilibrium_C(FinnedIn);
    const float NegativeEq = ComputeEquilibrium_C(NegativeIn);
    TestTrue(FString::Printf(TEXT("M=2 holds the sky-cooled body nearer the air: warmer than M=1, which is warmer than "
                                  "no forced term at all (M=0 %.3f < M=1 %.3f < M=2 %.3f)"), NegativeEq, PlainEq, FinnedEq),
        NegativeEq < PlainEq - 0.2f && PlainEq < FinnedEq - 0.2f);

    // A LEVEL has no such property: explicitly 1.
    const FThermalLevelKey Key = RS::Thermal::MakeTypeKey(FName(TEXT("ForcedConvectionProbe")));
    Subsys->RegisterLevel(Key, FMaterialThermal(), FVector::ZeroVector);
    if (const FThermalLevel* Level = Subsys->GetLevel(Key))
    {
        TestTrue(TEXT("a level resolves exactly 1"),
            BitsOf(Subsys->ResolveLevelInputs(Key, *Level).ForcedConvectionMultiplier) == BitsOf(1.0f));
    }
    else
    {
        AddError(TEXT("the probe level did not register"));
    }
    Subsys->RemoveLevel(Key);   // not part of the solve below

    // ---- (c) the solver, both dynamics modes -------------------------------------------------
    // Tier 2 (the Q_net integration): self-heating bodies started hot. More convection sheds the
    // heat faster.
    UThermalObjectComponent* PlainOde  = SpawnBody(1.0f, false, EThermalDynamicsMode::Tier2Physics, 500.0f);
    UThermalObjectComponent* FinnedOde = SpawnBody(2.0f, true, EThermalDynamicsMode::Tier2Physics, 500.0f);
    // The Tier-1 bodies from BELOW both equilibria, so a higher target and a shorter time constant
    // push the same way; the Tier-2 ones from well above the air.
    Plain->CurrentT_bulk_C = Finned->CurrentT_bulk_C = 0.0f;
    PlainOde->CurrentT_bulk_C = FinnedOde->CurrentT_bulk_C = 60.0f;

    Subsys->SetTimeOfDayRate(1.0f / 60.0f);   // one thermal minute per second
    for (int32 i = 0; i < 20; ++i)
    {
        Subsys->Tick(1.0f);
    }
    Subsys->SetTimeOfDayRate(0.0f);

    TestTrue(FString::Printf(TEXT("the solver moved the plain bodies (Tier 1: 0 -> %.3f, Tier 2: 60 -> %.3f)"),
            Plain->CurrentT_bulk_C, PlainOde->CurrentT_bulk_C),
        Plain->CurrentT_bulk_C > 0.5f && PlainOde->CurrentT_bulk_C < 59.5f);
    TestTrue(FString::Printf(TEXT("Tier 1: in the same wind the M=2 body, colder than the air, warms further (M=1 %.3f, M=2 %.3f)"),
            Plain->CurrentT_bulk_C, Finned->CurrentT_bulk_C),
        Finned->CurrentT_bulk_C > Plain->CurrentT_bulk_C + 0.05f);
    TestTrue(FString::Printf(TEXT("Tier 2: in the same wind the M=2 body, hotter than the air, cools further (M=1 %.3f, M=2 %.3f)"),
            PlainOde->CurrentT_bulk_C, FinnedOde->CurrentT_bulk_C),
        FinnedOde->CurrentT_bulk_C < PlainOde->CurrentT_bulk_C - 0.05f);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
