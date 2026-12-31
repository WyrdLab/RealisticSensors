// ThermalInputsRpcTests.cpp — the ANTI-DRIFT FENCE for `get_thermal_inputs`.
//
// The method's whole claim is that it reports what the SOLVER used: the same
// FThermalEqInputs, produced by the same resolver, never a second parallel
// resolution (the design is in rs_client's ThermalOps.get_inputs docstring; the
// env-field divergence lesson, ADR-0017/0018). A claim like that needs a check
// that goes red when it stops being true, so:
//
//   1. build the entry through the SAME builder the RPC handler calls
//      (RS::ThermalInputs::Fill{Component,Level}Entry),
//   2. resolve the inputs DIRECTLY through UThermalWorldSubsystem, and
//   3. compare all nineteen listed FThermalEqInputs fields AND all eighteen numeric
//      FThermalInputsProvenance fields by their wire names.
//
// The provenance half matters as much as the inputs half: it is what a reader
// uses to EXPLAIN a number (gain x alpha x vis x elev, the wind-augmented h_c,
// the resolved conditions), so a provenance field that silently stops matching
// misleads exactly as far as a wrong input would.
//
// Test 3 is the red proof: it perturbs each of the thirty-seven in turn and requires
// the comparator to REFUSE each one. Without it, a comparator that silently read
// zero from a misspelled field would pass every time and check nothing (mind: a
// green check is a claim about the CHECK).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -nop4 \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal;Quit" \
//     -TestExit="Automation Test Queue Empty"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Dom/JsonObject.h"   // Api/ThermalInputsJson.h only forward-declares it
#include "Api/ThermalInputsJson.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Thermal/ThermalLevelRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The wire spelling of every FThermalEqInputs field, paired with the field
     *  itself. ONE list — the comparator and the perturbation test both walk it,
     *  so a field added to the struct and not to the wire cannot pass by being
     *  forgotten in two places at once. */
    struct FFieldRef
    {
        const TCHAR* WireName;
        float FThermalEqInputs::* Member;
    };

    const TArray<FFieldRef>& InputFields()
    {
        static const TArray<FFieldRef> Fields = {
            { TEXT("t_self_c"),                  &FThermalEqInputs::TSelfC },
            { TEXT("air_c"),                     &FThermalEqInputs::AirC },
            { TEXT("sky_c"),                     &FThermalEqInputs::SkyC },
            { TEXT("f_sky"),                     &FThermalEqInputs::FSky },
            { TEXT("eps"),                       &FThermalEqInputs::Eps },
            { TEXT("hc_natural_w_per_m2k"),      &FThermalEqInputs::HcNaturalWPerM2K },
            { TEXT("v_rel_mps"),                 &FThermalEqInputs::VRelMps },
            // The component's shape multiplier on the forced-convection term (1 = the fit as it stands).
            { TEXT("forced_convection_multiplier"), &FThermalEqInputs::ForcedConvectionMultiplier },
            { TEXT("delta_solar_c"),             &FThermalEqInputs::DeltaSolarC },
            { TEXT("q_gen_w"),                   &FThermalEqInputs::QGenW },
            { TEXT("a_surf_m2"),                 &FThermalEqInputs::ASurfM2 },
            { TEXT("surf_flux_w_per_m2"),        &FThermalEqInputs::SurfFluxWPerM2 },
            { TEXT("source_coupling_sum_m2"),    &FThermalEqInputs::SourceCouplingSumM2 },
            { TEXT("source_coupling_t_sum_m2c"), &FThermalEqInputs::SourceCouplingTSumM2C },
            { TEXT("t_clamp_c"),                 &FThermalEqInputs::TClampC },
            // RS ADR-0033 offset fix (2026-09-24): the authored bias became an input.
            { TEXT("bulk_temp_offset_c"),        &FThermalEqInputs::BulkTempOffsetC },
            // ADR-0028 (the force-restore ground term) and ADR-0029 (the air-coupling scale).
            { TEXT("ground_h_w_per_m2k"),        &FThermalEqInputs::GroundHWPerM2K },
            { TEXT("t_deep_c"),                  &FThermalEqInputs::TDeepC },
            { TEXT("air_coupling_scale"),        &FThermalEqInputs::AirCouplingScale },
        };
        return Fields;
    }

    /** The same list for FThermalInputsProvenance's NUMERIC fields — every one the
     *  schema marks required. The non-numeric ones (precipitation_type, inertia,
     *  surface_conditions) and the three component-only labels are checked for
     *  presence separately; a string cannot be walked by a float-member table. */
    struct FProvFieldRef
    {
        const TCHAR* WireName;
        float FThermalInputsProvenance::* Member;
    };

    const TArray<FProvFieldRef>& ProvenanceFields()
    {
        static const TArray<FProvFieldRef> Fields = {
            { TEXT("air_c"),                    &FThermalInputsProvenance::AirC },
            { TEXT("sky_c"),                    &FThermalInputsProvenance::SkyC },
            { TEXT("humidity_pct"),             &FThermalInputsProvenance::Humidity_pct },
            { TEXT("precipitation_intensity"),  &FThermalInputsProvenance::PrecipitationIntensity },
            { TEXT("wind_mps"),                 &FThermalInputsProvenance::Wind_mps },
            { TEXT("h_c_w_per_m2k"),            &FThermalInputsProvenance::Hc_W_per_m2K },
            { TEXT("solar_bulk_gain_c"),        &FThermalInputsProvenance::SolarBulkGain_C },
            { TEXT("solar_surface_gain_c"),     &FThermalInputsProvenance::SolarSurfaceGain_C },
            { TEXT("sky_openness"),             &FThermalInputsProvenance::SkyOpenness },
            { TEXT("cloud_cover"),              &FThermalInputsProvenance::CloudCover },
            { TEXT("sky_view_factor"),          &FThermalInputsProvenance::SkyViewFactor },
            { TEXT("solar_absorptivity"),       &FThermalInputsProvenance::SolarAbsorptivity },
            { TEXT("emissivity"),               &FThermalInputsProvenance::Emissivity },
            { TEXT("tau_s"),                    &FThermalInputsProvenance::Tau_s },
            { TEXT("sun_visibility"),           &FThermalInputsProvenance::SunVisibility },
            { TEXT("elevation_factor"),         &FThermalInputsProvenance::ElevationFactor },
            // ADR-0027 — the shape half of the solar share. In this table (and so in test 3's
            // perturbation sweep) because it is exactly as load-bearing as elevation_factor: it
            // is half of what explains delta_solar_c, and a reader who cannot trust it cannot
            // tell a measured level from a flat-fallback one.
            { TEXT("solar_shape_factor"),       &FThermalInputsProvenance::SolarShapeFactor },
            { TEXT("atmospheric_factor"),       &FThermalInputsProvenance::AtmosphericFactor },
        };
        return Fields;
    }

    /** Relative tolerance: t_clamp_c is FLT_MAX when nothing clamps, and an absolute
     *  epsilon is meaningless at 3.4e38. A non-finite value on either side is
     *  compared EXACTLY — a relative tolerance around infinity is infinite, i.e. a
     *  comparator that accepts anything. */
    bool NumbersAgree(double Got, float Want)
    {
        const bool bFinite = FMath::IsFinite(Got) && FMath::IsFinite(Want);
        const float Tol = FMath::Max(1e-4f, FMath::Abs(Want) * 1e-6f);
        return !bFinite ? (static_cast<float>(Got) == Want)
                        : (FMath::Abs(static_cast<float>(Got) - Want) <= Tol);
    }

    /** True only when EVERY field of `Expected` is present in the entry's `Block`
     *  object under its wire name AND equal. A MISSING field is a mismatch, not a
     *  zero — a misspelled name must fail loudly, not compare against a default.
     *  `TableFn` supplies the (wire name, member) pairs; the two blocks share this
     *  ONE walk so the inputs fence and the provenance fence cannot diverge. */
    template <typename TStruct, typename TTable>
    bool BlockMatches(const FJsonObject& Entry, const TCHAR* Block,
                      const TStruct& Expected, const TTable& Table, FString& OutWhy)
    {
        const TSharedPtr<FJsonObject>* Obj = nullptr;
        if (!Entry.TryGetObjectField(Block, Obj) || !Obj || !Obj->IsValid())
        {
            OutWhy = FString::Printf(TEXT("entry carries no '%s' object"), Block);
            return false;
        }
        for (const auto& F : Table)
        {
            double Got = 0.0;
            if (!(*Obj)->TryGetNumberField(F.WireName, Got))
            {
                OutWhy = FString::Printf(TEXT("%s.%s is MISSING"), Block, F.WireName);
                return false;
            }
            const float Want = Expected.*(F.Member);
            if (!NumbersAgree(Got, Want))
            {
                OutWhy = FString::Printf(TEXT("%s.%s = %g, resolver says %g"),
                    Block, F.WireName, Got, Want);
                return false;
            }
        }
        return true;
    }

    bool InputsMatch(const FJsonObject& Entry, const FThermalEqInputs& Expected, FString& OutWhy)
    {
        return BlockMatches(Entry, TEXT("inputs"), Expected, InputFields(), OutWhy);
    }

    bool ProvenanceMatch(const FJsonObject& Entry, const FThermalInputsProvenance& Expected,
                         FString& OutWhy)
    {
        return BlockMatches(Entry, TEXT("provenance"), Expected, ProvenanceFields(), OutWhy);
    }

    /** The subject of the component tests: a Tier-1 receiver authored AWAY from the
     *  struct defaults on every value an authored property can move — ε, α, F_sky,
     *  the inertia preset, Q_gen, and a wet condition that makes the surface flux
     *  non-zero. A fence that only ever saw defaults would pass over a builder that
     *  emitted defaults.
     *
     *  Three fields still sit at their defaults, and nothing authored on a component
     *  moves them: v_rel_mps and hc_natural_w_per_m2k (no wind in the transient test
     *  world) and t_clamp_c (FLT_MAX — nothing clamps). The perturbation test is
     *  what covers those: it nudges every field in turn, defaults included.
     *  (forced_convection_multiplier is authored away from 1 here; with no wind it moves
     *  no output, and RealisticSensors.Thermal.ForcedConvectionMultiplier is what tests it in wind.) */
    UThermalObjectComponent* SpawnSubject(AActor* Host)
    {
        UThermalObjectComponent* C = NewObject<UThermalObjectComponent>(Host);
        C->Shape                 = EThermalSourceShape::Sphere;
        C->ShapeExtent           = 40.0f;
        C->Temperature_C         = 33.0f;
        C->Emissivity            = 0.83f;
        C->SolarAbsorptivity     = 0.21f;
        C->SkyViewFactorOverride = 0.7f;
        C->ForcedConvectionMultiplier = 1.5f;
        C->HeatGenerationRate_W  = 12.0f;
        C->ThermalInertia        = EThermalInertia::Slow;
        // An AUTHORED wet condition, literal coverage: gives a non-zero
        // surf_flux_w_per_m2 (Lewis-analogy evaporation, negative) without needing a
        // climate-profile asset the transient test world does not have.
        FAuthoredSurfaceCondition Wet;
        Wet.Kind     = FName(TEXT("Wet"));
        Wet.Coverage = 0.6f;
        C->AuthoredSurfaceConditions.Add(Wet);
        Host->AddInstanceComponent(C);
        C->RegisterComponent();
        return C;
    }
}

// ----------------------------------------------------------------------------
// 1 — the component entry equals a direct ResolveComponentInputs call
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalInputsComponentMatchesResolverTest,
    "RealisticSensors.Thermal.InputsRpc.ComponentMatchesResolver",
    TestFlags)
bool FRSThermalInputsComponentMatchesResolverTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys)
    {
        AddError(TEXT("UThermalWorldSubsystem not present on the transient test world."));
        return false;
    }

    UThermalObjectComponent* Subject = SpawnSubject(Fx.HostActor);

    // A sun, so delta_solar_c is a real product rather than the no-sun neutral.
    AActor* SunActor = Fx.World->SpawnActor<AActor>();
    UThermalObjectComponent* Sun = NewObject<UThermalObjectComponent>(SunActor);
    Sun->Shape          = EThermalSourceShape::Directional;
    Sun->Temperature_C  = 5500.0f;
    Sun->bSkipDynamics  = true;
    SunActor->AddInstanceComponent(Sun);
    Sun->RegisterComponent();
    // RS reads sun elevation from the thermal COMPONENT's own -X
    // (GetEffectiveDirectionOrPosition = -GetForwardVector), so a default-rotated sun
    // sits exactly ON the horizon and the elevation factor is 0. Pitch -90 puts
    // forward at -Z, hence "toward the sun" at +Z: overhead. Set on the COMPONENT,
    // not the actor — an instance component registered without an attach parent does
    // not inherit the actor's transform.
    Sun->SetWorldRotation(FRotator(-90.0f, 0.0f, 0.0f));
    TestTrue(TEXT("the test sun is above the horizon (else delta_solar_c is a neutral, "
                  "and the fence would compare zeros)"),
             Subsys->GetSolarElevationFactor() > 0.0f);

    // A second positional body, so the two source-coupling sums are non-zero.
    AActor* HotActor = Fx.World->SpawnActor<AActor>();
    HotActor->SetActorLocation(FVector(200.0f, 0.0f, 0.0f));
    UThermalObjectComponent* Hot = NewObject<UThermalObjectComponent>(HotActor);
    Hot->Shape         = EThermalSourceShape::Sphere;
    Hot->ShapeExtent   = 30.0f;
    Hot->Temperature_C = 90.0f;
    Hot->bSkipDynamics = true;
    HotActor->AddInstanceComponent(Hot);
    Hot->RegisterComponent();

    TestEqual(TEXT("registry holds the three components"), Subsys->GetRegistry().Num(), 3);

    // The builder the RPC handler calls, verbatim.
    TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
    RS::ThermalInputs::FillComponentEntry(*Subsys, *Subject, *Entry);

    // The direct resolution, at the same probe the builder uses.
    const FThermalEnvironment Env = Subsys->GetEnvironmentAt(Subject->GetComponentLocation());
    FThermalInputsProvenance DirectProv;
    const FThermalEqInputs Direct = Subsys->ResolveComponentInputs(Subject, Env, &DirectProv);

    FString Why;
    TestTrue(FString::Printf(TEXT("every inputs field matches the resolver (%s)"), *Why),
             InputsMatch(*Entry, Direct, Why));

    FString ProvWhy;
    TestTrue(FString::Printf(TEXT("every numeric provenance field matches the resolver (%s)"), *ProvWhy),
             ProvenanceMatch(*Entry, DirectProv, ProvWhy));

    // Non-neutral coverage: a fence that only ever compares zeros proves nothing.
    TestNotEqual(TEXT("delta_solar_c is a real product, not the no-sun neutral"),
                 Direct.DeltaSolarC, 0.0f);
    TestNotEqual(TEXT("surf_flux_w_per_m2 carries the authored wet evaporation"),
                 Direct.SurfFluxWPerM2, 0.0f);
    TestNotEqual(TEXT("source_coupling_sum_m2 sees the second body"),
                 Direct.SourceCouplingSumM2, 0.0f);
    TestEqual(TEXT("q_gen_w is the authored 12 W"), Direct.QGenW, 12.0f);

    // outputs / provenance: the two derived blocks the JSON adds on top.
    const TSharedPtr<FJsonObject>* Outputs = nullptr;
    if (Entry->TryGetObjectField(TEXT("outputs"), Outputs))
    {
        float TauScale = 1.0f;
        const float TEq = ComputeEquilibrium_C(Direct, &TauScale);
        TestEqual(TEXT("outputs.t_eq_c == ComputeEquilibrium_C(inputs)"),
                  static_cast<float>((*Outputs)->GetNumberField(TEXT("t_eq_c"))), TEq, 1e-3f);
        TestEqual(TEXT("outputs.t_now_c == the component's current bulk T"),
                  static_cast<float>((*Outputs)->GetNumberField(TEXT("t_now_c"))),
                  Subject->CurrentT_bulk_C, 1e-3f);
        // The bias is an INPUT since the ADR-0033 offset fix; `InputsMatch` above compares it,
        // and a component's is the explicit neutral.
        TestEqual(TEXT("inputs.bulk_temp_offset_c is 0 for a component (explicit neutral)"),
                  Direct.BulkTempOffsetC, 0.0f);
        TestFalse(TEXT("outputs no longer carries bulk_temp_offset_c (it moved to inputs)"),
                  (*Outputs)->HasField(TEXT("bulk_temp_offset_c")));
    }
    else
    {
        AddError(TEXT("component entry carries no 'outputs' object"));
    }

    const TSharedPtr<FJsonObject>* Prov = nullptr;
    if (Entry->TryGetObjectField(TEXT("provenance"), Prov))
    {
        TestEqual(TEXT("provenance.emissivity is the component's, not the default"),
                  static_cast<float>((*Prov)->GetNumberField(TEXT("emissivity"))), 0.83f, 1e-4f);
        TestEqual(TEXT("provenance.solar_absorptivity is alpha as consumed"),
                  static_cast<float>((*Prov)->GetNumberField(TEXT("solar_absorptivity"))), 0.21f, 1e-4f);
        TestEqual(TEXT("provenance.inertia is the authored preset"),
                  (*Prov)->GetStringField(TEXT("inertia")), FString(TEXT("slow")));
        TestEqual(TEXT("provenance.tau_s is the slow preset"),
                  static_cast<float>((*Prov)->GetNumberField(TEXT("tau_s"))), 14400.0f, 1e-2f);
        // The reported factors must reproduce delta_solar_c exactly — that is what makes them an
        // EXPLANATION rather than a handful of loose numbers.
        //
        // RE-CUT for ADR-0027 (Ref: ADR-0027). The band was `gain*alpha*vis*elevation_factor`,
        // which was the whole solar share until the share became
        //   gain * alpha * vis * solar_shape_factor * sin(elev)^(k-1).
        // It went red at 1.05 vs 4.2 — a factor of exactly 4, because this subject is a bare
        // component with no static mesh, so its m is the isotropic 0.25 fallback while
        // elevation_factor is ~1 overhead. That is the ADR landing, not a defect: the OLD product
        // is now only the flat-sheet special case. `elevation_factor` keeps reporting sin^k, so the
        // atmospheric remainder is recovered from it as elev^((k-1)/k) rather than by asking the
        // subsystem a second time — the wire has to be self-sufficient for a reader who only has
        // the JSON.
        // Every factor comes off the WIRE — `atmospheric_factor` included, which is why it is a
        // field of its own: recovering it from elevation_factor needs `k`, and reaching into
        // Subsys->SolarElevationExponent for it (as the first cut did) tests the C++ struct rather
        // than the JSON a reader actually holds.
        const float ElevFactor =
            static_cast<float>((*Prov)->GetNumberField(TEXT("elevation_factor")));
        const float Atm = static_cast<float>((*Prov)->GetNumberField(TEXT("atmospheric_factor")));
        const float Product =
            static_cast<float>((*Prov)->GetNumberField(TEXT("solar_bulk_gain_c")))
          * static_cast<float>((*Prov)->GetNumberField(TEXT("solar_absorptivity")))
          * static_cast<float>((*Prov)->GetNumberField(TEXT("sun_visibility")))
          * static_cast<float>((*Prov)->GetNumberField(TEXT("solar_shape_factor")))
          * Atm;
        TestEqual(TEXT("gain*alpha*vis*m*atm reproduces delta_solar_c from the WIRE ALONE (ADR-0027)"),
                  Product, Direct.DeltaSolarC, 1e-3f);

        // The re-cut has to be a real change of statement, not a looser spelling of the same one.
        // Stated as an EQUALITY on the ratio rather than a "does not equal": this subject is a bare
        // component with no static mesh, so its m is the isotropic 0.25 fallback and the OLD
        // product overstates delta_solar_c by exactly elevation_factor / (m * atm). A bare
        // != assertion could never go red under the ADR's own inversion — with the mechanism
        // reverted to flat, m becomes sin(elev) and the two products AGREE, which is precisely
        // when a "must differ" check should fail and it does.
        const float OldProduct =
            static_cast<float>((*Prov)->GetNumberField(TEXT("solar_bulk_gain_c")))
          * static_cast<float>((*Prov)->GetNumberField(TEXT("solar_absorptivity")))
          * static_cast<float>((*Prov)->GetNumberField(TEXT("sun_visibility")))
          * ElevFactor;
        TestEqual(TEXT("the pre-ADR-0027 product overstates it by exactly elev/(m*atm) — this "
                       "subject has no mesh, so m is the isotropic 0.25 fallback"),
                  OldProduct / FMath::Max(Direct.DeltaSolarC, KINDA_SMALL_NUMBER),
                  ElevFactor / FMath::Max(0.25f * Atm, KINDA_SMALL_NUMBER), 1e-2f);
        TestFalse(TEXT("...and that body's shape is reported as a FALLBACK, which is why"),
                  (*Prov)->GetBoolField(TEXT("shape_measured")));

        const TArray<TSharedPtr<FJsonValue>>* Conds = nullptr;
        if ((*Prov)->TryGetArrayField(TEXT("surface_conditions"), Conds) && Conds->Num() == 1)
        {
            const TSharedPtr<FJsonObject> C = (*Conds)[0]->AsObject();
            TestEqual(TEXT("the one condition is the authored Wet"),
                      C->GetStringField(TEXT("kind")), FString(TEXT("Wet")));
            TestTrue(TEXT("it is reported as AUTHORED"), C->GetBoolField(TEXT("authored")));
            TestEqual(TEXT("its coverage is the authored literal"),
                      static_cast<float>(C->GetNumberField(TEXT("coverage"))), 0.6f, 1e-4f);
            TestTrue(TEXT("its evaporation flux is negative (cooling)"),
                     C->GetNumberField(TEXT("flux_w_per_m2")) < 0.0);
        }
        else
        {
            AddError(TEXT("expected exactly one resolved surface condition"));
        }

        // Presence of every NON-numeric provenance name the schema requires. The
        // field table above walks floats only, so a string or bool that stopped
        // being emitted would slip through it entirely.
        // shape_measured is a BOOL, so it is not in the float table — exactly the shape of field
        // the sweep exists to catch (ADR-0027). `shape_member_count` went with the class mean
        // (ADR-0027 2b): a member owns its own level, so no key is a reduction over a
        // set and there is no count to report.
        for (const TCHAR* Name : { TEXT("precipitation_type"), TEXT("inertia"),
                                   TEXT("surface_conditions"), TEXT("skip_dynamics"),
                                   TEXT("dynamics_mode"), TEXT("directional"),
                                   TEXT("shape_measured") })
        {
            TestTrue(FString::Printf(TEXT("provenance.%s is present"), Name),
                     (*Prov)->HasField(Name));
        }

        // The Tier-1 labels (found in review): this call resolves Tier-1 for EVERY
        // component, so the entry has to say which ones the solver treats that way.
        TestEqual(TEXT("provenance.dynamics_mode names the component's mode"),
                  (*Prov)->GetStringField(TEXT("dynamics_mode")), FString(TEXT("Tier1Relaxation")));
        TestFalse(TEXT("a Sphere receiver is not directional"),
                  (*Prov)->GetBoolField(TEXT("directional")));
        TestFalse(TEXT("the subject is not skip-dynamics"),
                  (*Prov)->GetBoolField(TEXT("skip_dynamics")));

        // Positive control for dynamics_mode: a label only ever seen reading
        // "Tier1Relaxation" would pass just as well from a hardwired constant.
        Subject->DynamicsMode = EThermalDynamicsMode::Tier2Physics;
        TSharedPtr<FJsonObject> Tier2Entry = MakeShared<FJsonObject>();
        RS::ThermalInputs::FillComponentEntry(*Subsys, *Subject, *Tier2Entry);
        TestEqual(TEXT("provenance.dynamics_mode follows the component to Tier2Physics"),
                  Tier2Entry->GetObjectField(TEXT("provenance"))->GetStringField(TEXT("dynamics_mode")),
                  FString(TEXT("Tier2Physics")));
        Subject->DynamicsMode = EThermalDynamicsMode::Tier1Relaxation;
    }
    else
    {
        AddError(TEXT("component entry carries no 'provenance' object"));
    }

    // The positive control for those labels: the SUN is exactly the entry whose
    // Tier-1 numbers the solver never uses — directional AND skip-dynamics. If the
    // labels only ever read false they would say nothing.
    TSharedPtr<FJsonObject> SunEntry = MakeShared<FJsonObject>();
    RS::ThermalInputs::FillComponentEntry(*Subsys, *Sun, *SunEntry);
    const TSharedPtr<FJsonObject>* SunProv = nullptr;
    if (SunEntry->TryGetObjectField(TEXT("provenance"), SunProv))
    {
        TestTrue(TEXT("the sun entry reports directional=true"),
                 (*SunProv)->GetBoolField(TEXT("directional")));
        TestTrue(TEXT("the sun entry reports skip_dynamics=true"),
                 (*SunProv)->GetBoolField(TEXT("skip_dynamics")));
    }
    else
    {
        AddError(TEXT("sun entry carries no 'provenance' object"));
    }

    return true;
}

// ----------------------------------------------------------------------------
// 2 — the level entry equals a direct ResolveLevelInputs call
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalInputsLevelMatchesResolverTest,
    "RealisticSensors.Thermal.InputsRpc.LevelMatchesResolver",
    TestFlags)
bool FRSThermalInputsLevelMatchesResolverTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys)
    {
        AddError(TEXT("UThermalWorldSubsystem not present on the transient test world."));
        return false;
    }

    FMaterialThermal Mat;
    Mat.Emissivity        = 0.88f;
    Mat.SolarAbsorptivity = 0.42f;
    Mat.SkyViewFactor     = 1.0f;
    Mat.BulkTempOffset_C  = 3.5f;     // the authored bias — an INPUT to the pure fn (ADR-0033 fix)
    Mat.ThermalInertia    = EThermalInertia::Fast;
    // Non-default ground and air coupling, so the three ADR-0028 / ADR-0029 wire fields carry
    // three DISTINCT non-default numbers: a builder that crossed two of them, or wrote a
    // default, cannot match.
    Mat.GroundThermalInertia_tiu = 1200.0f;
    Mat.AirCouplingScale         = 4.0f;

    FThermalLevelKey Key;
    Key.Scope = EThermalLevelScope::Type;
    Key.Name  = FName(TEXT("Stone"));
    Subsys->RegisterLevel(Key, Mat, FVector(100.0f, 200.0f, 50.0f));
    // The deep temperature is seeded when the level first advances (its cold start); until
    // then `t_deep_c` is the struct's 0 and its row would compare a default.
    Subsys->AdvanceSeconds(1.0);

    const FThermalLevel* Level = Subsys->GetLevel(Key);
    if (!Level)
    {
        AddError(TEXT("RegisterLevel did not create the level."));
        return false;
    }

    TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
    RS::ThermalInputs::FillLevelEntry(*Subsys, Key, *Level, *Entry);

    FThermalInputsProvenance DirectProv;
    const FThermalEqInputs Direct = Subsys->ResolveLevelInputs(Key, *Level, &DirectProv);

    TestTrue(FString::Printf(TEXT("precondition: the resolver carries a ground conductance (%.4f), a deep temperature (%.4f) ")
                                  TEXT("and the air-coupling scale (%.4f), none a default and no two alike"),
                             Direct.GroundHWPerM2K, Direct.TDeepC, Direct.AirCouplingScale),
             Direct.GroundHWPerM2K > 0.0f && Direct.TDeepC != 0.0f && Direct.AirCouplingScale == 4.0f
                 && !FMath::IsNearlyEqual(Direct.GroundHWPerM2K, Direct.TDeepC, 1e-2f)
                 && !FMath::IsNearlyEqual(Direct.GroundHWPerM2K, Direct.AirCouplingScale, 1e-2f)
                 && !FMath::IsNearlyEqual(Direct.TDeepC, Direct.AirCouplingScale, 1e-2f));

    FString Why;
    TestTrue(FString::Printf(TEXT("every inputs field matches the level resolver (%s)"), *Why),
             InputsMatch(*Entry, Direct, Why));

    FString ProvWhy;
    TestTrue(FString::Printf(TEXT("every numeric provenance field matches the level resolver (%s)"),
                             *ProvWhy),
             ProvenanceMatch(*Entry, DirectProv, ProvWhy));

    // A KEY's neutrals are part of the contract, not an accident — assert them.
    TestEqual(TEXT("q_gen_w is the key neutral"),               Direct.QGenW, 0.0f);
    TestEqual(TEXT("a_surf_m2 is the key neutral"),             Direct.ASurfM2, 1.0f);
    TestEqual(TEXT("surf_flux_w_per_m2 is the key neutral"),    Direct.SurfFluxWPerM2, 0.0f);
    TestEqual(TEXT("source_coupling_sum_m2 is the key neutral"), Direct.SourceCouplingSumM2, 0.0f);

    const TSharedPtr<FJsonObject>* Outputs = nullptr;
    if (Entry->TryGetObjectField(TEXT("outputs"), Outputs))
    {
        float TauScale = 1.0f;
        // The resolver carries the bias IN the inputs, so t_eq_c is the pure equilibrium of
        // those inputs and nothing is added on top — the same single blend AdvanceLevels
        // steps toward. Adding it again here is exactly the double count the fix removed.
        const float TEq = ComputeEquilibrium_C(Direct, &TauScale);
        TestEqual(TEXT("outputs.t_eq_c == ComputeEquilibrium_C(inputs), bias included once"),
                  static_cast<float>((*Outputs)->GetNumberField(TEXT("t_eq_c"))), TEq, 1e-3f);
        TestEqual(TEXT("the level resolver carries the authored bias as an input"),
                  Direct.BulkTempOffsetC, 3.5f, 1e-6f);
        const TSharedPtr<FJsonObject>* InputsObj = nullptr;
        if (Entry->TryGetObjectField(TEXT("inputs"), InputsObj))
        {
            TestEqual(TEXT("inputs.bulk_temp_offset_c reports it on the wire"),
                      static_cast<float>((*InputsObj)->GetNumberField(TEXT("bulk_temp_offset_c"))),
                      3.5f, 1e-4f);
        }
        TestFalse(TEXT("outputs no longer carries bulk_temp_offset_c (it moved to inputs)"),
                  (*Outputs)->HasField(TEXT("bulk_temp_offset_c")));
        TestFalse(TEXT("a released level reports pinned=false"),
                  (*Outputs)->GetBoolField(TEXT("pinned")));
    }
    else
    {
        AddError(TEXT("level entry carries no 'outputs' object"));
    }

    const TSharedPtr<FJsonObject>* Prov = nullptr;
    if (Entry->TryGetObjectField(TEXT("provenance"), Prov))
    {
        TestEqual(TEXT("a key's sun visibility is 1 (contract section 3)"),
                  static_cast<float>((*Prov)->GetNumberField(TEXT("sun_visibility"))), 1.0f, 1e-6f);
        const TArray<TSharedPtr<FJsonValue>>* Conds = nullptr;
        TestTrue(TEXT("a level carries no surface conditions"),
                 (*Prov)->TryGetArrayField(TEXT("surface_conditions"), Conds) && Conds->Num() == 0);
        // The three component-only labels: a level has no dynamics mode and is
        // never a source, so emitting either would invent a property it has not got.
        for (const TCHAR* Name : { TEXT("skip_dynamics"), TEXT("dynamics_mode"),
                                   TEXT("directional") })
        {
            TestFalse(FString::Printf(TEXT("%s is component-only and absent on a level"), Name),
                      (*Prov)->HasField(Name));
        }
        // The shared names a level DOES owe.
        for (const TCHAR* Name : { TEXT("precipitation_type"), TEXT("inertia"),
                                   TEXT("surface_conditions"), TEXT("shape_measured") })
        {
            TestTrue(FString::Printf(TEXT("provenance.%s is present on a level"), Name),
                     (*Prov)->HasField(Name));
        }
        // ADR-0027 2b: `shape_member_count` is GONE from the wire, and its absence is asserted —
        // a reader who kept consuming it would otherwise read a missing field as 0, i.e. as "no
        // measurable members", about a key that has no members by construction.
        TestFalse(TEXT("provenance.shape_member_count is gone with the class mean (ADR-0027 2b)"),
                  (*Prov)->HasField(TEXT("shape_member_count")));
        TestEqual(TEXT("shape_measured on the wire equals the level resolver's"),
                  (*Prov)->GetBoolField(TEXT("shape_measured")), DirectProv.bShapeMeasured);
    }
    else
    {
        AddError(TEXT("level entry carries no 'provenance' object"));
    }

    return true;
}

// ----------------------------------------------------------------------------
// 2b — a level that rain has wetted says so beside its dry numbers (RS ADR-0066)
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalInputsWetLevelTest,
    "RealisticSensors.Thermal.InputsRpc.WetLevel",
    TestFlags)
bool FRSThermalInputsWetLevelTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!TestNotNull(TEXT("precondition: a world with a thermal subsystem"), Subsys)) { return false; }
    UThermalClimateProfile* Profile = NewObject<UThermalClimateProfile>(Fx.World);
    Subsys->DefaultClimateProfile = Profile;
    FMaterialThermal Road;
    Road.WaterHold_mm = 0.25f;
    FThermalLevelKey Key;
    Key.Scope = EThermalLevelScope::Type;
    Key.Name  = FName(TEXT("Road"));
    Subsys->RegisterLevel(Key, Road, FVector::ZeroVector);
    auto EntryOf = [Subsys, &Key]()
    {
        Subsys->ColdStartLevels();
        TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
        RS::ThermalInputs::FillLevelEntry(*Subsys, Key, *Subsys->GetLevel(Key), *Entry);
        return Entry;
    };
    TestFalse(TEXT("dry: no such object"), EntryOf()->HasField(TEXT("wet")));

    Profile->PrecipitationRate_mm_per_h = 5.0f;
    const TSharedPtr<FJsonObject> Entry = EntryOf();
    const TSharedPtr<FJsonObject>* Wet = nullptr;
    if (!TestTrue(TEXT("in the rain: there is one"), Entry->TryGetObjectField(TEXT("wet"), Wet))) { return false; }
    TestEqual(TEXT("all the water the road holds, mm"), (*Wet)->GetNumberField(TEXT("water_mm")), 0.25, 1.0e-6);
    TestEqual(TEXT("wet all over"), (*Wet)->GetNumberField(TEXT("wet_share")), 1.0);
    const FThermalLevel* Level = Subsys->GetLevel(Key);
    TestEqual(TEXT("its own temperature"), static_cast<float>((*Wet)->GetNumberField(TEXT("t_c"))), Level->WetTwin->T_C, 1.0e-4f);
    TestTrue(TEXT("which is below the dry one's"), Level->WetTwin->T_C < Level->T_C);
    TestEqual(TEXT("outputs.t_now_c is still the dry surface's"), static_cast<float>(Entry->GetObjectField(TEXT("outputs"))->GetNumberField(TEXT("t_now_c"))), Level->T_C, 1.0e-4f);
    return true;
}

// ----------------------------------------------------------------------------
// 3 — the fence goes RED: perturbing ANY of the listed fields is caught
//
// Without this, tests 1 and 2 are claims about the comparator. Here each field is
// nudged in turn and the comparator is REQUIRED to refuse — so a wire name that
// silently stops matching, or a field the builder forgets, cannot pass.
// ----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalInputsFenceCatchesDriftTest,
    "RealisticSensors.Thermal.InputsRpc.FenceCatchesDrift",
    TestFlags)
bool FRSThermalInputsFenceCatchesDriftTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!Subsys)
    {
        AddError(TEXT("UThermalWorldSubsystem not present on the transient test world."));
        return false;
    }

    UThermalObjectComponent* Subject = SpawnSubject(Fx.HostActor);

    TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
    RS::ThermalInputs::FillComponentEntry(*Subsys, *Subject, *Entry);

    const FThermalEnvironment Env = Subsys->GetEnvironmentAt(Subject->GetComponentLocation());
    FThermalInputsProvenance DirectProv;
    const FThermalEqInputs Direct = Subsys->ResolveComponentInputs(Subject, Env, &DirectProv);

    FString Why;
    TestTrue(TEXT("unperturbed, the entry matches"), InputsMatch(*Entry, Direct, Why));
    FString ProvWhy;
    TestTrue(TEXT("unperturbed, the provenance matches"),
             ProvenanceMatch(*Entry, DirectProv, ProvWhy));

    TestEqual(TEXT("the comparator walks all nineteen listed FThermalEqInputs fields"),
              InputFields().Num(), 19);   // +ground_h_w_per_m2k, +t_deep_c (ADR-0028), +air_coupling_scale (ADR-0029), +forced_convection_multiplier
    TestEqual(TEXT("the comparator walks all eighteen numeric provenance fields"),
              ProvenanceFields().Num(), 18);   // +solar_shape_factor, +atmospheric_factor (ADR-0027)

    // A relative nudge, so it exceeds the comparator's relative tolerance for
    // t_clamp_c (FLT_MAX) as well as for a field sitting at 0. Shrink rather than
    // grow: Base * 1.01f at FLT_MAX is +inf — a perturbation that leaves the value's
    // magnitude class, not a drift.
    auto Nudge = [](float Base) { return (FMath::Abs(Base) > 1.0f) ? (Base * 0.99f) : (Base + 1.0f); };

    for (const FFieldRef& F : InputFields())
    {
        FThermalEqInputs Perturbed = Direct;
        Perturbed.*(F.Member) = Nudge(Perturbed.*(F.Member));

        FString PerturbWhy;
        const bool bMatched = InputsMatch(*Entry, Perturbed, PerturbWhy);
        TestFalse(FString::Printf(TEXT("a changed inputs.%s is CAUGHT"), F.WireName), bMatched);
    }

    for (const FProvFieldRef& F : ProvenanceFields())
    {
        FThermalInputsProvenance Perturbed = DirectProv;
        Perturbed.*(F.Member) = Nudge(Perturbed.*(F.Member));

        FString PerturbWhy;
        const bool bMatched = ProvenanceMatch(*Entry, Perturbed, PerturbWhy);
        TestFalse(FString::Printf(TEXT("a changed provenance.%s is CAUGHT"), F.WireName), bMatched);
    }

    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
