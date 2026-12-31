// ThermalInputsJson.cpp — see Public/Api/ThermalInputsJson.h.
#include "Api/ThermalInputsJson.h"

#include "Dom/JsonObject.h"   // the header only forward-declares FJsonObject
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Thermal/ThermalLevelRegistry.h"

namespace
{
    const TCHAR* InertiaToString(EThermalInertia In)
    {
        switch (In)
        {
        case EThermalInertia::Fast:   return TEXT("fast");
        case EThermalInertia::Slow:   return TEXT("slow");
        case EThermalInertia::Medium:
        default:                      return TEXT("medium");
        }
    }

    // NOTE: no `default:` — a model added later must never be REPORTED as the humidity form.
    // `sky_c` is derived now, so its label is the reader's only way to know which physics made it.
    const TCHAR* ClearSkyModelToString(EClearSkyModel In)
    {
        switch (In)
        {
        case EClearSkyModel::Humidity: return TEXT("humidity");
        case EClearSkyModel::Fixed:    return TEXT("fixed");
        }
        return TEXT("<unknown>");
    }

    const TCHAR* PrecipitationToString(EPrecipitationType In)
    {
        switch (In)
        {
        case EPrecipitationType::Rain: return TEXT("rain");
        case EPrecipitationType::Snow: return TEXT("snow");
        case EPrecipitationType::Clear:
        default:                       return TEXT("clear");
        }
    }

    // NOTE: no `default:` — a mode added later must never be REPORTED as Tier-1.
    // Reading a Tier-3 entry's numbers as the solve's is exactly the misread the
    // label exists to prevent, so an unmapped value says so out loud instead.
    const TCHAR* DynamicsModeToString(EThermalDynamicsMode In)
    {
        switch (In)
        {
        case EThermalDynamicsMode::Tier1Relaxation: return TEXT("Tier1Relaxation");
        case EThermalDynamicsMode::Tier2Physics:    return TEXT("Tier2Physics");
        }
        return TEXT("<unknown>");
    }

    /** Every FThermalEqInputs field, by its C++ name in snake_case. The ONE place
     *  the struct is spelled on the wire — both entry kinds share it, so a
     *  component and a level can be compared field by field. */
    TSharedPtr<FJsonObject> InputsToJson(const FThermalEqInputs& In)
    {
        TSharedPtr<FJsonObject> J = MakeShared<FJsonObject>();
        J->SetNumberField(TEXT("t_self_c"),                  In.TSelfC);
        J->SetNumberField(TEXT("air_c"),                     In.AirC);
        J->SetNumberField(TEXT("sky_c"),                     In.SkyC);
        J->SetNumberField(TEXT("f_sky"),                     In.FSky);
        J->SetNumberField(TEXT("eps"),                       In.Eps);
        J->SetNumberField(TEXT("hc_natural_w_per_m2k"),      In.HcNaturalWPerM2K);
        J->SetNumberField(TEXT("v_rel_mps"),                 In.VRelMps);
        // The component's shape multiplier on the forced term (h_c = h_natural + M·5·v^0.8),
        // as consumed (floored at 0). 1 for every level and for a component that authors none.
        J->SetNumberField(TEXT("forced_convection_multiplier"), In.ForcedConvectionMultiplier);
        J->SetNumberField(TEXT("delta_solar_c"),             In.DeltaSolarC);
        J->SetNumberField(TEXT("q_gen_w"),                   In.QGenW);
        J->SetNumberField(TEXT("a_surf_m2"),                 In.ASurfM2);
        J->SetNumberField(TEXT("surf_flux_w_per_m2"),        In.SurfFluxWPerM2);
        J->SetNumberField(TEXT("source_coupling_sum_m2"),    In.SourceCouplingSumM2);
        J->SetNumberField(TEXT("source_coupling_t_sum_m2c"), In.SourceCouplingTSumM2C);
        // No clamp is TNumericLimits<float>::Max() (~3.4e38) — reported verbatim
        // rather than as a sentinel string, so the number stays a number.
        J->SetNumberField(TEXT("t_clamp_c"),                 In.TClampC);
        // ADR-0028 — the force-restore ground term. `ground_h_w_per_m2k` is `P·sqrt(ω/2)`,
        // one more conductance in the blend, and `t_deep_c` is what it pulls toward. Both 0
        // for a COMPONENT (no key but a level has ground) and for every level whose material
        // authors no `GroundThermalInertia_tiu` — a reader that sees h = 0 is looking at the
        // pre-ADR model exactly, which is the point of the value being physical rather than
        // a switch.
        J->SetNumberField(TEXT("ground_h_w_per_m2k"),        In.GroundHWPerM2K);
        J->SetNumberField(TEXT("t_deep_c"),                  In.TDeepC);
        // ADR-0029 — how many times the generic flat-slab air exchange this material gets.
        // 1 for every RS preset but `Vegetation`, which ships 4 (ADR-0029 decision 5), and
        // anything else means some CONTENT authored it — and 1 for every COMPONENT (which has no
        // FMaterialThermal to read it from — the scale is level-only, stated at the
        // resolver). The RESOLVED extra weight `h_x = (scale−1)·h_c` is not here but in
        // `outputs`: `h_c` is the wind-augmented coefficient the pure equilibrium forms, so
        // `h_x` is a property of the blend, like `solar_rise_c`, and not of the resolution.
        J->SetNumberField(TEXT("air_coupling_scale"),        In.AirCouplingScale);
        // ADR-0033 offset fix — the authored bias is an INPUT to the blend now (a source beside
        // the solar rise), so it is reported here with the other inputs rather than in
        // `outputs` as something added to the answer. 0 for every component.
        J->SetNumberField(TEXT("bulk_temp_offset_c"),        In.BulkTempOffsetC);
        return J;
    }

    /** The shared half — everything the resolver's provenance struct carries. The
     *  component-only labels (`skip_dynamics`, `dynamics_mode`, `directional`) are
     *  added by FillComponentEntry, which is the only caller that has a component
     *  to read them off. */
    TSharedPtr<FJsonObject> ProvenanceToJson(const FThermalInputsProvenance& P)
    {
        TSharedPtr<FJsonObject> J = MakeShared<FJsonObject>();
        J->SetNumberField(TEXT("air_c"),                    P.AirC);
        J->SetNumberField(TEXT("sky_c"),                    P.SkyC);
        // ADR-0030 — `sky_c` is DERIVED since 2026-09-21, so these three say how. `sky_model`
        // "humidity" means it followed air_c and humidity_pct through the Li/Brunt form;
        // "fixed" means the profile stated the clear sky outright. `sky_emissivity` is the
        // all-sky broadband ε behind it (`sky_c = ε^¼·air_c` in kelvin, so a reader can check
        // the number rather than trust it), after the cloud term — compare it with cloud_cover
        // to see how much of it is cloud. `vapour_pressure_hpa` is the P_w the humidity form
        // used; it is 0 under "fixed", where nothing read the humidity.
        J->SetStringField(TEXT("sky_model"),                ClearSkyModelToString(P.SkyModel));
        J->SetNumberField(TEXT("sky_emissivity"),           P.SkyEmissivity);
        J->SetNumberField(TEXT("vapour_pressure_hpa"),      P.VapourPressure_hPa);
        // ADR-0031 — the SECOND sky. `sky_c` above is BROADBAND and is the one the equilibrium in
        // `outputs` used; these two are the 8-14 µm hemispherical sky the SENSOR reflects and
        // renders its background against, resolved at the same site from the same P_w and the
        // same effective cloud fraction. They are 24-37 K apart under a clear sky, and that is
        // the point: a reader comparing a level temperature with an apparent temperature is
        // looking at two quantities computed against two different skies, deliberately.
        // `sky_inband_emissivity` is eps_w,all, so `sky_inband_c` can be reproduced as
        // `B_8-14^-1(sky_inband_emissivity * B_8-14(air_c))` rather than trusted.
        J->SetNumberField(TEXT("sky_inband_c"),             P.SkyInbandC);
        J->SetNumberField(TEXT("sky_inband_emissivity"),    P.SkyInbandEmissivity);
        // Decision 2b — `cloud_cover` is what the scene AUTHORED; this is what the cloud term
        // used. They differ exactly when it is precipitating, because it cannot precipitate out
        // of a clear sky, and without this field a reader could not reproduce `sky_emissivity`
        // from `cloud_cover` on a rainy frame.
        J->SetNumberField(TEXT("cloud_fraction_effective"), P.CloudFractionEffective);
        // The rate the SKY saw: the maximum anywhere along this point's composition chain, which
        // is what the deck is made of. It differs from `precipitation_intensity` exactly under a
        // roof — a volume that overrides precipitation to 0 keeps its surfaces dry without
        // punching a hole in the cloud above them.
        J->SetNumberField(TEXT("sky_precipitation_intensity"), P.SkyPrecipitationIntensity_mm_per_h);
        J->SetNumberField(TEXT("humidity_pct"),             P.Humidity_pct);
        J->SetStringField(TEXT("precipitation_type"),       PrecipitationToString(P.PrecipitationType));
        J->SetNumberField(TEXT("precipitation_intensity"),  P.PrecipitationIntensity);
        J->SetNumberField(TEXT("wind_mps"),                 P.Wind_mps);
        J->SetNumberField(TEXT("h_c_w_per_m2k"),            P.Hc_W_per_m2K);
        J->SetNumberField(TEXT("solar_bulk_gain_c"),        P.SolarBulkGain_C);
        J->SetNumberField(TEXT("solar_surface_gain_c"),     P.SolarSurfaceGain_C);
        J->SetNumberField(TEXT("sky_openness"),             P.SkyOpenness);
        J->SetNumberField(TEXT("cloud_cover"),              P.CloudCover);
        J->SetNumberField(TEXT("solar_absorptivity"),       P.SolarAbsorptivity);
        J->SetNumberField(TEXT("emissivity"),               P.Emissivity);
        J->SetNumberField(TEXT("sky_view_factor"),          P.SkyViewFactor);
        J->SetStringField(TEXT("inertia"),                  InertiaToString(P.Inertia));
        J->SetNumberField(TEXT("tau_s"),                    P.Tau_s);
        J->SetNumberField(TEXT("sun_visibility"),           P.SunVisibility);
        J->SetNumberField(TEXT("elevation_factor"),         P.ElevationFactor);
        // ADR-0027 — the SHAPE half of the solar share. `solar_shape_factor` is the key's own mean
        // incidence m; `shape_measured` false means it is a FALLBACK (an unmeasurable mesh's
        // isotropic 0.25, a POOLED class/type key — flat since 2b, because every actor of it
        // owns its own level — or the ambient key, flat by design) rather than geometry.
        // A reader reproduces delta_solar_c as
        //   solar_bulk_gain_c * solar_absorptivity * sun_visibility * solar_shape_factor
        //     * atmospheric_factor
        // and, when solar_shape_factor == sin(elev), solar_shape_factor * atmospheric_factor IS
        // elevation_factor, so it reduces to the old gain*alpha*vis*elevation_factor.
        // (An earlier note here wrote the last factor as `elevation_factor^((k-1)/k)`. Correct as
        // arithmetic — elevation_factor is sin^k — but useless to a reader, because `k` is not on
        // the wire. That is exactly why atmospheric_factor is a field of its own.)
        J->SetNumberField(TEXT("solar_shape_factor"),       P.SolarShapeFactor);
        J->SetNumberField(TEXT("atmospheric_factor"),       P.AtmosphericFactor);
        J->SetBoolField  (TEXT("shape_measured"),           P.bShapeMeasured);

        TArray<TSharedPtr<FJsonValue>> Conds;
        Conds.Reserve(P.SurfaceConditions.Num());
        for (const FThermalResolvedCondition& RC : P.SurfaceConditions)
        {
            TSharedPtr<FJsonObject> C = MakeShared<FJsonObject>();
            C->SetStringField(TEXT("kind"),           RC.Cond.Kind.ToString());
            C->SetNumberField(TEXT("coverage"),       RC.Cond.Coverage);
            C->SetNumberField(TEXT("flux_w_per_m2"),  RC.Cond.EnergyBalanceFlux_W_per_m2);
            C->SetBoolField  (TEXT("authored"),       RC.bAuthored);
            Conds.Add(MakeShared<FJsonValueObject>(C));
        }
        J->SetArrayField(TEXT("surface_conditions"), Conds);
        return J;
    }

    TSharedPtr<FJsonObject> OutputsToJson(float TEqC, float TauScale,
                                          float TNowC, bool bPinned, bool bFixed,
                                          const FThermalEqDetail& Detail)
    {
        TSharedPtr<FJsonObject> J = MakeShared<FJsonObject>();
        J->SetNumberField(TEXT("t_eq_c"),              TEqC);
        J->SetNumberField(TEXT("tau_scale"),           TauScale);
        // ADR-0028 decision 6/7 — the REALISED solar rise: `delta_solar_c` is what the
        // resolver handed the blend, this is what `t_eq_c` actually carries after the blend
        // divided by its total weight. They differ exactly when the key has an extra weight
        // (ground, or a coupled source), and the material pattern about this key has to be
        // scaled by the same ratio (`solar_rise_c / delta_solar_c`) or its shaded end leaves
        // this equilibrium. A referee that wants "the sun's share of this level" wants THIS.
        // CAVEAT (R14): the blend's rise is formed BEFORE the snow cold-layer clamp, so where
        // that clamp BINDS (`t_eq_c == t_clamp_c`) this over-reports what `t_eq_c` carries by
        // whatever the clamp removed. Said rather than fixed: the clamp is a min() on the
        // final answer, not a term, so there is no "clamped share of the sun" to apportion —
        // a reader compares `t_eq_c` with `t_clamp_c` to see whether it bound.
        J->SetNumberField(TEXT("solar_rise_c"),        Detail.SolarRiseC);
        // ADR-0029 — the EXTRA air conductance `h_x = (air_coupling_scale − 1)·h_c` the
        // blend carried, W/m²K. 0 at scale 1. With `provenance.h_c_w_per_m2k` it gives the
        // material's effective air exchange (`h_c + h_x`), which is the number the research
        // note's table is in; it is also the second of the two extra weights that make
        // `solar_rise_c` differ from `delta_solar_c`, so a reader can apportion the
        // dilution between the ground and the coupling instead of inferring it.
        J->SetNumberField(TEXT("air_extra_h_w_per_m2k"), Detail.AirExtraHWPerM2K);
        J->SetNumberField(TEXT("t_now_c"),             TNowC);
        J->SetBoolField  (TEXT("pinned"),              bPinned);
        J->SetBoolField  (TEXT("fixed"),               bFixed);
        return J;
    }
}

void RS::ThermalInputs::FillComponentEntry(UThermalWorldSubsystem& TWS,
                                           const UThermalObjectComponent& Comp,
                                           FJsonObject& OutEntry)
{
    // The same probe StepODE uses — the component's own location.
    const FThermalEnvironment Env = TWS.GetEnvironmentAt(Comp.GetComponentLocation());

    FThermalInputsProvenance Prov;
    const FThermalEqInputs In = TWS.ResolveComponentInputs(&Comp, Env, &Prov);

    float TauScale = 1.0f;
    FThermalEqDetail Detail;
    const float TEqC = ComputeEquilibrium_C(In, &TauScale, &Detail);

    OutEntry.SetObjectField(TEXT("inputs"), InputsToJson(In));
    // A component is never pinned or fixed-temperature — those are registry states.
    OutEntry.SetObjectField(TEXT("outputs"),
        OutputsToJson(TEqC, TauScale, Comp.CurrentT_bulk_C,
                      /*bPinned*/ false, /*bFixed*/ false, Detail));

    // The three labels that say whether the Tier-1 resolution above is what the
    // SOLVER used. StepODE routes a component by these: Tier-2 integrates the Q_net
    // ODE instead, a skip-dynamics component holds at its target, and a directional
    // component is a SOURCE, never a receiver. This call resolves Tier-1 for all of
    // them — it is an inspector, not the solve — so the entry has to SAY so rather
    // than let a reader assume (found in review).
    TSharedPtr<FJsonObject> ProvJson = ProvenanceToJson(Prov);
    ProvJson->SetBoolField  (TEXT("skip_dynamics"), Prov.bSkipDynamics);
    ProvJson->SetStringField(TEXT("dynamics_mode"), DynamicsModeToString(Comp.DynamicsMode));
    ProvJson->SetBoolField  (TEXT("directional"),   Comp.IsDirectional());
    OutEntry.SetObjectField(TEXT("provenance"), ProvJson);
}

void RS::ThermalInputs::FillLevelEntry(const UThermalWorldSubsystem& TWS,
                                       const FThermalLevelKey& Key,
                                       const FThermalLevel& Level,
                                       FJsonObject& OutEntry)
{
    FThermalInputsProvenance Prov;
    // The KEY as well as the value since ADR-0027: the solar share is the mean incidence of the
    // surface the key OWNS, so the resolver cannot answer from the stored temperature alone.
    const FThermalEqInputs In = TWS.ResolveLevelInputs(Key, Level, &Prov);

    float TauScale = 1.0f;
    FThermalEqDetail Detail;
    // The authored bias is IN `In` (inputs.bulk_temp_offset_c) and so already in t_eq_c —
    // the same single blend AdvanceLevels steps toward (ADR-0033 offset fix).
    const float TEqC = ComputeEquilibrium_C(In, &TauScale, &Detail);

    OutEntry.SetObjectField(TEXT("inputs"), InputsToJson(In));
    OutEntry.SetObjectField(TEXT("outputs"),
        OutputsToJson(TEqC, TauScale, Level.T_C,
                      Level.bPinned, Level.Mat.bFixedTemperature, Detail));
    OutEntry.SetObjectField(TEXT("provenance"), ProvenanceToJson(Prov));
    // RS ADR-0066: only while there is a wet surface, so a dry level's entry is what it was.
    if (Level.WetTwin.IsSet())
    {
        TSharedPtr<FJsonObject> Wet = MakeShared<FJsonObject>();
        Wet->SetNumberField(TEXT("water_mm"),  Level.WetTwin->Water_mm);
        Wet->SetNumberField(TEXT("wet_share"), Level.WetTwin->WetShare);
        Wet->SetNumberField(TEXT("t_c"),       Level.WetTwin->T_C);
        OutEntry.SetObjectField(TEXT("wet"), Wet);
    }
}
