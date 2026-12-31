#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Thermal/ThermalSky.h"   // EClearSkyModel + the pure sky resolve (ADR-0030)
#include "ThermalEnvironment.generated.h"

class UCurveFloat;
class AWindDirectionalSource;

/**
 * EPrecipitationType — the falling precipitation phase at a point in the world, derived from
 * precipitation presence and the composed air temperature (ADR-0018). `Sleet` deferred to v2 (the
 * mixed-phase melt/refreeze model wants its own surface-condition kind; until then, author rain +
 * low temperature).
 *
 * v1 thermal coupling per kind:
 *   Clear → no surface condition contribution; humidity still applies
 *   Rain  → wetness (Lewis-analogy evap cooling) + ε boost on wet surfaces
 *   Snow  → cold-layer override (snow-covered surface T clamped to T_air-ish)
 *
 * NOTE: fog is not a phase. A fog density, visibility and droplet size that no physics read were
 * deleted with the `Fog` phase (ADR-0048 decision 4).
 * TODO(fog): fog returns as `fog_visibility_m` when there is fog physics. That physics includes the
 * sky: a ground fog is an optically thick long-wave emitter at the air temperature, so it should
 * drive the cloud term `n_eff` toward 1 (RS::Thermal::EffectiveCloudFraction).
 *
 * (R14 / M3.10.12; see ADR-0006 surface-conditions abstraction + ADR-0011
 * weather-state-is-spatial.)
 */
UENUM(BlueprintType)
enum class EPrecipitationType : uint8
{
    Clear UMETA(DisplayName = "Clear"),
    Rain  UMETA(DisplayName = "Rain"),
    Snow  UMETA(DisplayName = "Snow"),
};

/**
 * FThermalEnvironment — the resolved "what the world is like here, now" set.
 *
 * Returned by `UThermalWorldSubsystem::GetEnvironmentAt(WorldLocation)`: the
 * values are already resolved through the `AWeatherEnvironmentVolume` stack
 * (highest-priority volume containing the point, per-parameter `bOverride_X`,
 * falling back to lower-priority volumes / an `bUnbound` volume / the subsystem
 * defaults) AND — for `AirTemperature_C` — already evaluated at the current
 * `TimeOfDay_Hours`, with `SkyTemperature_C` RESOLVED from the final air,
 * humidity and cloud cover by `RS::Thermal::ResolveSky` (ADR-0030). The thermal
 * solver and (later) the per-pixel material consume this; they never read raw
 * subsystem/sensor scalars.
 *
 * TWO-STAGE FIELD (ADR-0030 decision 5). DURING composition `SkyTemperature_C`
 * carries the CLEAR-sky DRIVER, so a soft volume edge lerps a driver and not a
 * collapsed product; at the END of `GetEnvironmentAtHour` it is replaced by the
 * resolved sky and `SkyEmissivity` / `VapourPressure_hPa` are filled in beside it.
 * Everything outside the resolver sees only the resolved form.
 *
 * "Environment" = the air & sky you convect with and exchange longwave with; a
 * `UThermalObjectComponent` source is a *radiating body* — different concept,
 * different home. See docs/adr/0004-environment-as-volumes.md. (M3.10.7.)
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FThermalEnvironment
{
    GENERATED_BODY()

    /** Air temperature here, NOW (°C) — already evaluated at the current time of
     *  day from the climate profile / diurnal curve. Drives convection
     *  (`Q_conv ≈ h_c · A · (T_air − T_surf)`) and the warm side of the longwave
     *  ground exchange (`T_ground ≈ T_air`). */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float AirTemperature_C = 20.0f;

    /** Effective blackbody temperature of the open sky (°C), AFTER the ADR-0030 resolve:
     *  `T_sky = ε_sky^(1/4)·T_air` in kelvin, with ε from the live air + humidity (or a fixed
     *  clear-sky value) and the cloud term. It therefore TRACKS the air through the day —
     *  roughly 12-17 K below it in temperate summer, more in dry air, ~3 K below under a low
     *  overcast. Drives the cold side of the longwave exchange and the reflected radiance on
     *  low-ε surfaces. Ref: Li, Jiang & Coimbra 2017 Eq. 22c; Martin & Berdahl 1984 cloud term.
     *
     *  Mid-composition this slot holds the CLEAR-sky driver instead — see the struct comment.
     *
     *  SINCE ADR-0031 THIS IS THE BALANCE'S SKY ONLY. What a long-wave camera sees reflected is
     *  `SkyTemperatureInband_C` below, and the two are 24-37 K apart under a clear sky. Reading
     *  this one in a RENDER path is a silent +17…+30 K error on bare metal; reading the in-band
     *  one in the BALANCE would break the energy budget ADR-0030 fixed. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float SkyTemperature_C = -40.0f;

    // ADR-0031: the 8-14 µm HEMISPHERICAL sky temperature (°C) — the sky a long-wave CAMERA
    // sees, and the endpoint of the `(1 − ε)` REFLECTED term and of the sky background pixel.
    // Resolved beside `SkyTemperature_C` at the same end-of-composition site, from the same
    // vapour pressure and the same effective cloud fraction, through Berdahl & Martin's
    // measured dew-point → total → window-emissivity chain and a band-integrated Planck inverse.
    //
    // In the atmospheric window the clear atmosphere is nearly transparent, so this runs far
    // BELOW the broadband value — about −16 °C against +9 °C at TemperateSummer's mean, −28
    // against +9 in the Desert preset — and closes toward it under cloud (Overcast: +9 against
    // +15). It is what makes bare metal read cold in a thermal image.
    //
    // STATED LIMIT (ADR-0031 decision 3): HEMISPHERICAL, i.e. correct for a horizontal DIFFUSE
    // reflector. A horizontal specular one sees the zenith and is 10-15 K colder; a VERTICAL
    // surface sees half warm horizon sky and half ground and is 28-39 K WARMER. Vehicles and
    // walls are vertical, so for those this number errs COLD. The per-pixel version needs a
    // material pass — see the `DEBT(physics)` at `ComputeTemperatureField` (ThermalFrameCompute.cpp).
    //
    // 0 means this environment never went through the resolve (a hand-built struct), the same
    // reading `SkyEmissivity = 0` carries.
    /** The 8-14 µm hemispherical sky temperature (°C) a long-wave camera sees: the sky any face-up
     *  diffuse surface reflects (by 1 − ε), and the sky's own pixels. Far colder than
     *  SkyTemperature_C under a clear sky. 0 = never resolved (a hand-built struct). */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float SkyTemperatureInband_C = 0.0f;

    /** All-sky 8-14 µm WINDOW emissivity (`ε_w,all`) behind `SkyTemperatureInband_C`, after the
     *  in-band cloud term. Report-only; nothing re-derives the sky from it. Typically 0.33-0.53
     *  clear — well below `SkyEmissivity`, which is the whole content of ADR-0031. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float SkyInbandEmissivity = 0.0f;

    // ADR-0032: the CLEAR-sky in-band window emissivity, BEFORE the cloud term, and the LBL-scale
    // TOTAL (pyrgeometer) emissivity behind it. Together they are everything
    // `RS::Thermal::BuildSkyTiltTable` needs to rebuild this frame's `eps_w(β)` table: the total
    // supplies the Martin & Berdahl ANGULAR shape, the clear window emissivity supplies the level,
    // and `CloudFractionEffective` below supplies the deck. They travel on the environment rather
    // than being re-resolved at the sensor because a sensor sees a COMPOSED environment (volumes,
    // bands, soft edges) and re-resolving from its air/humidity would silently disagree with the
    // sky the same environment already reports.
    //
    // `SkyInbandTotalEmissivityLBL = 1` means GREY — a saturated atmosphere or an indoor ceiling,
    // which has no angular structure and gives a flat table. 0 in BOTH means this environment
    // never went through the resolve, the same reading `SkyEmissivity = 0` carries.
    /** The clear-sky 8-14 µm window emissivity, before the cloud term: with
     *  SkyInbandTotalEmissivityLBL and CloudFractionEffective it sets how the thermal sensor's
     *  reflected sky varies with surface tilt. 0 in both = never resolved. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float SkyInbandClearEmissivity = 0.0f;

    /** The clear-sky TOTAL (broadband) emissivity behind SkyInbandClearEmissivity, at the
     *  pyrgeometer scale: it sets the angular shape of that tilt dependence. 1 = grey (no angular
     *  structure: a flat table); 0 in both = never resolved. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float SkyInbandTotalEmissivityLBL = 0.0f;

    /** The air temperature a `Fixed` clear sky was AUTHORED against — the profile's own
     *  `AirTemperatureMean_C`, or its `AirTemperature_C` where it pins air. A DRIVER, like
     *  `SkyTemperature_C` under `Fixed`: it travels through composition and blends at a soft
     *  edge, and it is inert under `Humidity`.
     *
     *  It exists so the in-band twin of an authored sky can be pinned (ADR-0031 decision 1,
     *  amended 2026-09-22). The broadband resolve returns an authored sky verbatim whatever the
     *  live air is doing; without a reference air the in-band twin could not, and it drifted
     *  −0.6 K per +1 K of air — the opposite sign to any real sky. Nothing else reads it, and it
     *  adds nothing to the environment signature: `FoldProfileBase` already folds both
     *  `AirTemperatureMean_C` and the air pin. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float ClearSkyReferenceAir_C = 20.0f;

    /** Which model produced `SkyTemperature_C` (ADR-0030 decision 3). Carried on the environment
     *  rather than looked up from the profile because composition can BLEND regions: a soft edge
     *  between a `Humidity` region and a `Fixed` one resolves both sides' clear-sky temperatures,
     *  lerps those, and reports `Fixed` at the blended value (`LerpEnvironment`). */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    EClearSkyModel ClearSkyModel = EClearSkyModel::Humidity;

    /** All-sky broadband emissivity behind `SkyTemperature_C`, after the cloud term. Report-only
     *  — nothing downstream re-derives the sky from it. 0 means this environment never went
     *  through the end-of-composition resolve (a hand-built struct). */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float SkyEmissivity = 0.0f;

    /** Water-vapour partial pressure, hPa, that the `Humidity` model used. Report-only; 0 under
     *  `Fixed`, where nothing sampled the humidity. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float VapourPressure_hPa = 0.0f;

    /** The cloud fraction the sky resolve ACTUALLY used (ADR-0030 decision 2b). Equals
     *  `CloudCover` except where there is precipitation OVERHEAD, which forces it toward 1 — it
     *  cannot precipitate out of a clear sky. Report-only; the resolve already applied it. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float CloudFractionEffective = 0.0f;

    /** The precipitation rate the SKY sees, mm/h — the MAXIMUM seen anywhere along this point's
     *  composition chain (bedrock profile → altitude bands → volumes, with their runtime overrides), not the
     *  rate falling ON the receiver (ADR-0030 decision 2b, corrected).
     *
     *  THE DISTINCTION IS THE WHOLE POINT. A volume that overrides precipitation to 0 is a ROOF,
     *  not a hole in the clouds: the surface under it stays dry, and it still looks up at the
     *  same overcast deck as everything around it. Driving the cloud term from the receiver's own
     *  `PrecipitationIntensity` put an 18 K step in the sky across such a volume's edge — S08's
     *  indoor plate, at sky-view 1.0, read −27.26 °C under a snow cell while the plate beside it
     *  read −9.35. The deck belongs to the ATMOSPHERE; the wetness belongs to the RECEIVER.
     *
     *  `PrecipitationIntensity` above keeps driving wetting and evaporation, and only that. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    float SkyPrecipitationIntensity_mm_per_h = 0.0f;

    /** Upper bound on a surface's sky view factor here, [0..1] — ~1 outdoors under
     *  open sky, ~0 indoors / under heavy cover. The per-object `F_sky =
     *  min(geometric upward-trace result, this, per-object SkyViewFactorOverride)`;
     *  the `(1 − F_sky)` complement sees the warm environment (≈ air temp).
     *  Ref: ISO 13790 §11.4.6 sky form factor; isotropic `F_sky = (1+cos β)/2`. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float SkyOpenness = 0.3f;

    /** AUTHORED cloud cover [0..1] (already applied to `SkyTemperature_C` above — as a RISE IN
     *  SKY EMISSIVITY since ADR-0030, not a lerp toward air; retained here so consumers that want
     *  it raw — e.g. a future overcast-diffuses-the-sun term — can read it). What the sky resolve
     *  actually used is `CloudFractionEffective`, which precipitation can raise above this. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float CloudCover = 0.0f;

    /** Base (still-air) convection coefficient `h_c_natural`, W/(m²·K). Buoyancy-only natural
     *  convection over a flat surface ≈ 3–5 (indoors / outdoors without wind). Wind adds a forced
     *  term in the solver per `ComputeEffectiveConvectionCoeff`:
     *      h_c_effective = h_natural + K · |WindVelocity − Actor.GetVelocity()|^0.8   (K=5, M3.10.8 R10)
     *  So this should be the pure natural value; let `WindVelocity` carry the breeze. Ref: ASHRAE
     *  Fundamentals (h_o = h_c + h_r); EN ISO 6946 R_se. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment", meta = (ClampMin = "0.0"))
    float ConvectionCoefficient_W_per_m2K = 4.0f;

    /** Bulk solar-load gain (°C) at full sun, full absorptivity, sun at zenith: a
     *  fully-absorptive sun-exposed object's equilibrium rises ~this much above
     *  what air+sky alone imply. Folds insolation · exposed-fraction · 1/h_total
     *  into one knob; scaled per-tick by `max(0, sin(elevation))^k`, by the
     *  object's `SolarAbsorptivity`, and by sun visibility. ~20 clear-sky noon,
     *  ~4 overcast. (Was `UThermalWorldSubsystem::SolarLoadGain_C`.) */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment", meta = (ClampMin = "0.0"))
    float SolarBulkGain_C = 20.0f;

    /** Per-pixel sunlit-face gain (°C): how much above its bulk a fully sun-facing
     *  pixel renders (the zero-mean sun-shade layer, axis 3). (Was
     *  `FThermalConfig::SolarGain_C`.)
     *  TODO(refactor): unify with `SolarBulkGain_C` — both express "how much the
     *  sun warms things"; the surface one should be derivable from the bulk one
     *  plus the cos-θ normal pattern. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment", meta = (ClampMin = "0.0"))
    float SolarSurfaceGain_C = 15.0f;

    /** Ambient wind velocity here, world-space, m/s. Consumed by forced convection (M3.10.8 R10):
     *  the solver computes `h_c_effective = h_natural + 5·|WindVelocity − Actor.GetVelocity()|^0.8`
     *  per-object, so a still pole in 5 m/s wind and a drone flying at 5 m/s in still air see the
     *  same forced-convection bump (~22 W/m²K total with h_natural=4). A thermal component scales
     *  the forced term for its shape (`UThermalObjectComponent::ForcedConvectionMultiplier`, 1 by
     *  default). */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Environment")
    FVector WindVelocity = FVector::ZeroVector;

    // ---------------- Weather (R14 / M3.10.12) ----------------
    //
    // The world's weather state, resolved per location. The thermal solver consumes these to
    // drive surface-condition deposition (wetness from rain, snow cover from snow) and evaporative
    // cooling magnitude (humidity gates how fast water leaves a wet surface). See ADR-0006 (surface
    // conditions) + ADR-0011 (weather-is-spatial).
    //
    // v1 is all-static: weather doesn't ramp in/out, surface conditions don't carry their own
    // ODE state (no CurrentWetness with τ_drying yet) — they're derived from these fields each
    // tick. v2 adds the dynamic state via the same Tier-1-pattern reuse.

    /** RESOLVED, EMERGENT precipitation kind here — synthesised ONCE at the end of
     *  `GetEnvironmentAt` from PRESENCE (`PrecipitationIntensity>0`) + the composed `AirTemperature_C`
     *  (rain above 0 °C, snow at/below), else Clear.
     *  This is the wire format every downstream `switch(PrecipitationType)` reads. NOT authored:
     *  weather volumes / climate profiles / `set_environment` carry presence only, never
     *  the rain↔snow phase (ADR-0018 Cond 2/9 — emergence; falling-phase only per Cond 11). */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Weather")
    EPrecipitationType PrecipitationType = EPrecipitationType::Clear;

    /** Precipitation rate (mm/hr) — and, since M3.10.14 slice 3, the precip PRESENCE bit: `>0`
     *  means precipitation is falling here (its rain/snow phase is then derived from air temp).
     *  Drives the *amount* of wetness deposited on rain-exposed surfaces per tick (Tier-1 deposition:
     *  `Coverage += k_dep · intensity · dt`, clamped to 1) and analogously for snow accumulation.
     *  Light drizzle ~0.5; steady rain ~5; heavy ~25; cloudburst 50+. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Weather", meta = (ClampMin = "0.0"))
    float PrecipitationIntensity = 0.0f;

    /** Relative humidity [0..100] %, dry-bulb. Drives the Δρ_vapor term in Lewis-analogy
     *  evaporation: `Q_evap = h_mass · A · (ρ_v,sat(T_surf) − ρ_v,air) · L_v · wetness`. Higher
     *  humidity ⇒ smaller driving Δρ ⇒ less evap cooling per unit wetness. 50% temperate-summer
     *  default; ~20% desert; ~95% tropical / pre-rain. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Weather", meta = (ClampMin = "0.0", ClampMax = "100.0"))
    float Humidity_pct = 50.0f;

    /** How wet the surfaces of levels are here, set by hand (RS ADR-0066): 0 dry whatever rains, 1 wholly wet, held there. -1 (the
     *  default): from the rain. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|Weather", meta = (ClampMin = "-1.0", ClampMax = "1.0"))
    float Wetness = -1.0f;
};

/**
 * FSurfaceCondition — one "thing sitting on top of an actor's normal thermal surface" — wet,
 * snow-covered, frosted, dusty, sooted, scorched. The data shape from ADR-0006: every
 * condition is a 5-tuple, evaluated per-actor per frame against the local environment, and
 * lerped into the surface by `Coverage`.
 *
 * Effective applied properties (the consumer code does this lerp):
 *   ε_eff       = lerp(material.ε, EmissivityTarget,    Coverage)
 *   α_eff       = lerp(material.α, AbsorptivityTarget,  Coverage)
 *   T_clamp     = (Coverage > threshold) ? BulkTempClamp_C : MAX     (slice 6 / R14 snow)
 *   Q_balance  += EnergyBalanceFlux_W_per_m2 × A_surf × Coverage     (slice 4-5 / R14 evap)
 *
 * `Kind` is purely a label (Wet / Snow / Frost / Dust / Soot / Scorch / authored kinds) —
 * the solver/MID-push doesn't switch on it; the 5 numeric fields drive everything. Slice 3
 * (R14 / M3.10.12) ships Wet + Snow; slice 4-6 wire Q_flux + T_clamp into the solver; v2+
 * adds stateful coverage (CurrentWetness ODE) and per-pixel coverage via axis-4 RTs.
 *
 * R14 / M3.10.12; ADR-0006.
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FSurfaceCondition
{
    GENERATED_BODY()

    /** Label only — "Wet" / "Snow" / authored kind. Consumers don't switch on it (the 5
     *  numeric fields drive behavior); used in diagnostic logs + DumpSurfaceConditions. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|SurfaceCondition")
    FName Kind = NAME_None;

    /** 0..1, fraction of surface covered. Lerps every property below into the underlying
     *  material's value. Sourced from world × actor exposure (environmental), an explicit
     *  literal (authored), or a stateful ODE (v2). */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|SurfaceCondition", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float Coverage = 0.0f;

    /** ε this kind's wholly-covered surface takes (Coverage=1). Wet=0.96; Snow=0.85. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|SurfaceCondition", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float EmissivityTarget = 0.95f;

    /** α_solar this kind's wholly-covered surface takes (Coverage=1). Wet=material.α (rain
     *  doesn't change solar absorptivity meaningfully); Snow=0.15 (high snow albedo). When
     *  the evaluator wants "leave alpha alone", it sets this equal to the actor's material
     *  α and the lerp is a no-op. */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|SurfaceCondition", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float AbsorptivityTarget = 0.9f;

    /** Cold-layer cap (°C, upper bound). When `Coverage > kClampActivationThreshold`
     *  (0.1 in v1), the solver applies `T_target = min(T_target, BulkTempClamp_C)`
     *  in both Tier-1 (T_eq) and Tier-2 (post-integration NewT). Snow uses 0°C —
     *  warming flux that would push above 0°C is absorbed as latent-heat melt
     *  (v1 simplification: no melt-depth tracking). `TNumericLimits<float>::Max()`
     *  (the default) means "no clamp — this condition only changes ε/α/Q".
     *  Composition: `T_clamp_effective = min(stacked conditions' T_clamp)`.
     *  Wired into both solvers by slice 6 / #13 (R14 / M3.10.12). */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|SurfaceCondition")
    float BulkTempClamp_C = TNumericLimits<float>::Max();

    /** Heat-balance contribution (W/m²) scaled by `Coverage × A_surf` into the solver's
     *  Q_net. Negative = cooling (e.g. evap cooling on a wet surface). 0 = no energy
     *  contribution (Snow is 0 — the clamp does the work; Dust is 0 — passive optical).
     *  Wired into both solver paths: Tier-1 ComputeEquilibriumTemp_C (slice 4 / #11) and
     *  Tier-2 StepODE (slice 5 / #12). */
    UPROPERTY(BlueprintReadOnly, Category = "Thermal|SurfaceCondition")
    float EnergyBalanceFlux_W_per_m2 = 0.0f;
};

/**
 * FAuthoredSurfaceCondition — per-actor authored entry parsed from
 * `RS_SurfaceCondition=<kind>[,<coverage_or_auto>]`. Stored on
 * `UThermalObjectComponent::AuthoredSurfaceConditions` after `RescanActorForThermalTags`.
 *
 * - `Coverage < 0` (or unset) ⇒ "auto" — derive from world state (the environmental path).
 * - `Coverage >= 0`           ⇒ literal — used verbatim, ignores world weather AND shelter
 *                              per ADR-0006 (authoring intent overrides environment).
 *
 * `Kind` is free-form (FName) — v1 understands "wet" / "snow"; future kinds slot in by
 * data without C++ changes to this struct.
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FAuthoredSurfaceCondition
{
    GENERATED_BODY()

    // FIXME: an unknown kind's EmissivityTarget is the component's Emissivity
    // (EvaluateSurfaceConditions), but the render composes it over the actor's baseline ε, which an
    // RS_Thermal eps= tag may have set instead (UThermalSensor's BaselineEps). So eps=0.1 on the tag,
    // Emissivity 0.95 on the component, RS_SurfaceCondition=soot,0.8 renders ε 0.78, not 0.1. The
    // fix: an unknown kind's target is the baseline it is composed over (or it is not added).
    /** The condition: "wet" or "snow", in any case; None is skipped. Another kind leaves the solve
     *  alone, but in the render it pulls ε toward the component's Emissivity by its coverage, which
     *  is a change when an RS_Thermal eps= tag set the actor's ε (a known bug). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|SurfaceCondition")
    FName Kind = NAME_None;

    /** -1.0 = "auto" (derive from world); 0..1 = literal coverage. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|SurfaceCondition",
        meta = (ClampMin = "-1.0", ClampMax = "1.0"))
    float Coverage = -1.0f;
};

/** One field of an FThermalEnvOverrides, named as the field is (ADR-0048), so one override can be
 *  cleared on its own (UThermalWorldSubsystem::ClearEnvOverride). */
enum class EThermalEnvOverrideField : uint8
{
    AirTemperatureMean_C,
    AirTemperatureRange_C,
    AirTemperaturePeakHour_h,
    ClearSkyModel,
    ClearSkyTemperature_C,
    ConvectionCoefficient_W_per_m2K,
    SolarBulkGain_C,
    SolarSurfaceGain_C,
    AirTemperature_C,
    Humidity_pct,
    CloudCover_frac,
    PrecipitationRate_mm_per_h,
    Wetness_frac,
    WindVelocity_m_per_s,
};

// ADR-0048 decision 1 and "Where the overrides sit": the runtime environment state is one of these
// for the world and one per registered volume, held by UThermalWorldSubsystem and never written to
// an asset or a placed volume. Its field names are the ADR's C++ names (decision 5's rule), the same
// as the climate profile's; RealisticSensors.Thermal.EnvNames.FormatMapsToAssetFields holds them to it.
/**
 * FThermalEnvOverrides — one layer's runtime environment overrides (ADR-0048): one optional value per
 * field, unset meaning "as authored". The world's set is applied with the bedrock climate profile (the
 * air override acting exactly as the profile's air pin); a volume's climate fields are applied with
 * its own profile, and its weather fields over its authored overrides.
 */
struct REALISTICSENSORS_API FThermalEnvOverrides
{
    // ---- climate: read where the layer's climate profile is applied ----
    /** The daily mean air temperature, °C; with no air override, also the fixed sky's reference air. */
    TOptional<float> AirTemperatureMean_C;
    /** The daily swing, peak to trough, °C. */
    TOptional<float> AirTemperatureRange_C;
    /** The warmest hour of the day, h (read by the parametric cosine only). */
    TOptional<float> AirTemperaturePeakHour_h;
    /** How the clear sky is answered (ADR-0030). */
    TOptional<EClearSkyModel> ClearSkyModel;
    /** The Fixed model's clear-sky temperature, °C. */
    TOptional<float> ClearSkyTemperature_C;
    /** Still-air convection coefficient, W/(m²·K). */
    TOptional<float> ConvectionCoefficient_W_per_m2K;
    /** The sun's bulk warming, °C. */
    TOptional<float> SolarBulkGain_C;
    /** The sun's surface warming, °C. */
    TOptional<float> SolarSurfaceGain_C;

    // ---- weather ----
    /** Air temperature, °C, held at every hour. On the world layer it is the bedrock's air pin: it sets
     *  the reference air of a fixed sky too. On a volume it sets the air only, as an authored override. */
    TOptional<float> AirTemperature_C;
    /** Relative humidity, %. */
    TOptional<float> Humidity_pct;
    /** Cloud cover, 0 to 1. */
    TOptional<float> CloudCover_frac;
    /** Precipitation rate, mm/h; the world layer's seeds the sky's precipitation. */
    TOptional<float> PrecipitationRate_mm_per_h;
    /** How wet the surfaces of levels are, held by hand, 0 to 1; -1: from the rain (RS ADR-0066). */
    TOptional<float> Wetness_frac;
    /** Wind, world space, m/s. Replaces whatever wind the layer resolves, a wind actor's included. */
    TOptional<FVector> WindVelocity_m_per_s;

    /** @return True when no field is set. */
    bool IsEmpty() const;

    /** @return A copy holding only this set's climate fields (the eight before AirTemperature_C). */
    FThermalEnvOverrides ClimateOnly() const;

    /** @return A copy holding only this set's weather fields (AirTemperature_C and those after it). */
    FThermalEnvOverrides WeatherOnly() const;

    /** Set every field Other sets, leaving the rest as they are.
     *  @param Other  The fields to set. */
    void Merge(const FThermalEnvOverrides& Other);

    /** Unset one field.
     *  @param Field  The field to unset.
     *  @return True when it was set. */
    bool Clear(EThermalEnvOverrideField Field);

    /** @return The set fields as `Name=value` pairs joined by ", ", or "(none)" — for logs. */
    FString Describe() const;

    /** @return Every field's C++ name, climate fields first, from the one field list IsEmpty, Merge,
     *          Clear and Describe use (each is also an EThermalEnvOverrideField value of that name). */
    static TArray<FString> FieldNames();
};

/**
 * UThermalClimateProfile — a reusable bundle of environment parameter *values*
 * plus the diurnal air-temperature *shape*. An `AWeatherEnvironmentVolume`
 * references one (or sets values inline); `UThermalWorldSubsystem` holds one as
 * the global fallback. The intent is a small library of shipped presets —
 * temperate-summer / desert / coastal-winter / mountain / ocean / … — plus user
 * custom. See docs/adr/0004-environment-as-volumes.md. (M3.10.7.)
 */
UCLASS(BlueprintType)
class REALISTICSENSORS_API UThermalClimateProfile : public UDataAsset
{
    GENERATED_BODY()

public:
    // ---------------- Diurnal air temperature ----------------
    //
    // Three modes, in priority order: (1) AirTemperatureCurve — absolute °C vs hour, used verbatim
    // (the per-measured-site escape hatch); (2) DiurnalShapeCurve — a NORMALIZED shape (peak-to-trough
    // ≈ 1, daily mean ≈ 0) the model scales by AirTemperatureRange_C and offsets by
    // AirTemperatureMean_C — the diurnal shape is ~climate-independent, so most profiles share one
    // curve (or leave it null) and only tune the amplitude/mean; (3) neither ⇒ the parametric cosine
    // (the zero-config default — AirTemperatureMean_C / AirTemperatureRange_C / AirTemperaturePeakHour_h).

    /** Air temperature directly, °C vs hour-of-day [0,24). If set, used verbatim — overrides the
     *  shape curve, mean, range and peak-hour entirely. For a site where you have measured data. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Air Temperature")
    TObjectPtr<UCurveFloat> AirTemperatureCurve;

    /** Normalized diurnal *shape*: X = hour-of-day [0,24), Y = temperature offset (author so the
     *  daily mean ≈ 0 and the peak-to-trough range ≈ 1.0). Air temp = `AirTemperatureMean_C +
     *  AirTemperatureRange_C · DiurnalShapeCurve(t)`. Null ⇒ the parametric cosine
     *  (`cos(2π·(t − AirTemperaturePeakHour_h)/24)`), so this is purely opt-in — replace it with a more
     *  realistic curve (slow warm to ~15:00, faster cool to a pre-dawn minimum; cf. ASHRAE clear-day
     *  profiles) when you want, in the curve editor. Ignored when AirTemperatureCurve is set.
     *  TODO(feature): ship a `Curve_DiurnalRealistic` asset, or swap the null-fallback `cos` for a
     *  hardcoded ASHRAE hourly table. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Air Temperature",
        meta = (EditCondition = "AirTemperatureCurve == nullptr"))
    TObjectPtr<UCurveFloat> DiurnalShapeCurve;

    /** 24-hour mean air temperature (°C) — the diurnal form's centreline (used by both the shape-curve
     *  and the cosine; ignored only if AirTemperatureCurve is set). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Air Temperature",
        meta = (EditCondition = "AirTemperatureCurve == nullptr", ClampMin = "-90", ClampMax = "70"))
    float AirTemperatureMean_C = 20.0f;

    /** Full peak-to-trough diurnal air-temperature swing (°C) — scales the shape curve / cosine.
     *  ~9 typical mid-latitude clear day; ~20+ desert; ~5 humid/coastal; ~0–1 indoor (HVAC). 0 =
     *  constant air temperature. Ignored only if AirTemperatureCurve is set. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Air Temperature",
        meta = (EditCondition = "AirTemperatureCurve == nullptr", ClampMin = "0.0", ClampMax = "40.0"))
    float AirTemperatureRange_C = 10.0f;

    /** Hour of day at which air temperature peaks — lags solar noon by ~2–3 h. Used **only** by the
     *  parametric cosine fallback (`T_air(t) = AirTemperatureMean_C +
     *  (AirTemperatureRange_C/2)·cos(2π·(t − AirTemperaturePeakHour_h)/24)`); when a shape curve is set, the
     *  curve itself places the peak. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Air Temperature",
        meta = (EditCondition = "AirTemperatureCurve == nullptr && DiurnalShapeCurve == nullptr", ClampMin = "0.0", ClampMax = "24.0"))
    float AirTemperaturePeakHour_h = 15.0f;

    /** Hold the air temperature at `AirTemperature_C` at every hour, in place of the daily cycle
     *  (ADR-0018 slice 3; was the profile's air "pin" until ADR-0048 decision 5 gave air one name
     *  everywhere). The diurnal model is bypassed entirely, and the fixed sky's reference air is
     *  this value too. Authored only: the world's runtime `air_temperature_c` (set_environment)
     *  acts the same way and writes no asset (ADR-0048). Default off ⇒ the diurnal model is
     *  unchanged. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Air Temperature", meta = (InlineEditConditionToggle))
    bool bOverride_AirTemperature = false;
    /** Air temperature, °C, held at every hour in place of the daily cycle while
     *  bOverride_AirTemperature is on. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Air Temperature",
        meta = (DisplayName = "Air Temperature (held at every hour)", EditCondition = "bOverride_AirTemperature",
                ClampMin = "-90", ClampMax = "70"))
    float AirTemperature_C = 20.0f;

    // ---------------- Sky ----------------

    /** How the clear sky is answered here (ADR-0030 decision 3). `Humidity` — the DEFAULT, and
     *  what every existing `DA_Climate_*` asset loads with, because a property that did not exist
     *  when the asset was saved has no entry in its tagged-property record and takes the class
     *  default at load. `Fixed` — use `ClearSkyTemperature_C` below verbatim, for an indoor
     *  profile or a scene whose sky is KNOWN (measured, or a deliberate radiometric test sky).
     *  The cloud term applies under both. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sky")
    EClearSkyModel ClearSkyModel = EClearSkyModel::Humidity;

    /** Effective *clear*-sky blackbody temperature (°C) — read ONLY when `ClearSkyModel` is
     *  `Fixed` (under `Humidity` the clear sky is computed from the live air and `Humidity_pct`,
     *  and this field is inert). The cloud term then applies on top either way, so this is the
     *  CLEAR value, not the effective one.
     *
     *  NOT the air temperature — much colder, because the upper atmosphere is cold and the
     *  8–13 µm "sky window" sees out to space; the drop below air depends on humidity (~12 °C in
     *  humid temperate, ~16–23 °C in dry air). Indoors / under glass: set this *equal to the air
     *  temperature* and `ClearSkyModel = Fixed` (glass is LWIR-opaque — you exchange longwave
     *  with the ceiling at room temperature, not the cold sky).
     *
     *  Ref: Li, Jiang & Coimbra 2017; Berdahl & Martin 1984. (The old default came from Swinbank
     *  1963 evaluated ONCE at the day's mean air temperature — a temperature-only form that is
     *  9.7 % rRMSE against SURFRAD and reads a desert sky ~8 K too warm; research note §4.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sky",
        meta = (ClampMin = "-90", ClampMax = "30", EditCondition = "ClearSkyModel == EClearSkyModel::Fixed"))
    float ClearSkyTemperature_C = -10.0f;

    /** Cloud cover [0..1]. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sky", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float CloudCover_frac = 0.0f;

    /** Sky-openness cap [0..1] — 1 open sky, ~0.3 suburban, ~0 indoors. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sky", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float SkyOpenness = 1.0f;

    // ---------------- Convection / wind ----------------

    /** Base (still-air) convection coefficient `h_c_natural`, W/(m²·K) — natural (buoyancy-driven)
     *  convection only, ~3–5. Wind adds a forced term in the solver per M3.10.8 R10:
     *      h_c_effective = h_natural + 5·|WindVelocity_m_per_s − Actor.GetVelocity()|^0.8
     *  Author this as the pure-natural value and let `WindVelocity_m_per_s` carry the breeze. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Convection", meta = (ClampMin = "0.0"))
    float ConvectionCoefficient_W_per_m2K = 4.0f;

    /** Ambient wind velocity, world-space, m/s — the climate baseline (`WindActor` overrides this
     *  if set; an `AWeatherEnvironmentVolume` with `bOverride_Wind=true` overrides both). The
     *  forced-convection term scales by `|WindVelocity_m_per_s − Actor.GetVelocity()|^0.8` per object —
     *  a still pole in 5 m/s wind and a drone flying at 5 m/s in still air both see the same
     *  convective bump (~+18 W/m²K). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Convection")
    FVector WindVelocity_m_per_s = FVector::ZeroVector;

    /** Optional link to a UE `AWindDirectionalSource` in the level — when set, the resolved wind
     *  is `Actor->Speed · Actor->GetForwardVector() · WindUnitScale` (live, world-space), and the
     *  manual `WindVelocity_m_per_s` above is ignored. Lets foliage (SpeedTree) and thermal share one wind
     *  authoring source — rotate the actor to change wind direction; the thermal solver picks it
     *  up next tick. (UE's Speed field is dimensionless-ish in the foliage shader path; use
     *  `WindUnitScale` to map it to m/s for thermal purposes.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Convection")
    TSoftObjectPtr<AWindDirectionalSource> WindActor;

    /** Multiplier from UE wind `Speed` to m/s for thermal forced convection. Decouples the thermal
     *  response from the visual/foliage tuning of the same actor — if the foliage looks right at
     *  `Speed=1` but that corresponds to a 5 m/s breeze for thermal, set `WindUnitScale=5`.
     *  Ignored unless `WindActor` is set. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Convection", meta = (ClampMin = "0.0", EditCondition = "!WindActor.IsNull()"))
    float WindUnitScale = 1.0f;

    // ---------------- Solar ----------------

    /** Bulk solar-load gain (°C): the ΔT above air that a fully-absorptive surface in *direct* sun at
     *  zenith reaches at equilibrium. Physically ≈ `I_solar_peak / (h_c + h_r)` — clear-sky noon
     *  insolation ~1000 W/m² (temperate) / ~1100 (desert) / ~500 (low winter sun), `h_r` ≈ 4εσT_m³ ≈ 5;
     *  so ~40 °C outdoors with a light breeze (this is why dark asphalt hits 50–65 °C on a 25 °C day),
     *  and *higher* indoors / behind glass (lower `h_c` carries less heat away — the parked-car effect).
     *  Whether a given surface actually gets this is geometric (the occlusion trace toward the sun —
     *  a roof above it ⇒ ~0; a gap/skylight ⇒ full); scaled per-tick by `max(0, sin(elevation))^k`, by
     *  the object's `SolarAbsorptivity`, and by sun visibility. ~8 overcast. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Solar", meta = (ClampMin = "0.0"))
    float SolarBulkGain_C = 35.0f;

    /** Per-pixel sunlit-face gain (°C): how much above its bulk a fully sun-facing pixel renders (the
     *  zero-mean axis-3 sun-shade layer) — same `≈ I_peak/(h_c+h_r)` scale as the bulk gain; keep ≈ it.
     *  TODO(refactor): derive from `SolarBulkGain_C` + the cos-θ normal pattern (see ThermalSensor). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Solar", meta = (ClampMin = "0.0"))
    float SolarSurfaceGain_C = 35.0f;

    // ---------------- Weather (R14 / M3.10.12) ----------------
    //
    // Bedrock weather values for this climate. An AWeatherEnvironmentVolume may inline-override any
    // of these per-region via its bOverride_* flags (PPV pattern, same as Wind). See ADR-0006 +
    // ADR-0011 + FThermalEnvironment for field semantics.

    // NOTE: there is no authored precipitation *phase* here. Rain↔snow is emergent — synthesised
    // from the composed air temperature in GetEnvironmentAt (ADR-0018 Cond 2/9). A climate carries
    // precip PRESENCE (PrecipitationRate_mm_per_h>0) only.

    /** Precipitation rate (mm/hr) — see FThermalEnvironment::PrecipitationIntensity. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather", meta = (ClampMin = "0.0"))
    float PrecipitationRate_mm_per_h = 0.0f;

    // NOTE: it wets levels, not objects with a thermal component: those keep the wetness the rain gives them
    // (UThermalWorldSubsystem::EvaluateSurfaceConditions) or the one an RS_SurfaceCondition tag authors.
    /** How wet surfaces are, set by hand: 0 dry whatever rains, 1 wholly wet, held there for as long as it is set. -1 (the
     *  default): the rain wets them and they dry (RS ADR-0066). See FThermalEnvironment::Wetness. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather", meta = (ClampMin = "-1.0", ClampMax = "1.0"))
    float Wetness_frac = -1.0f;

    /** Relative humidity [0..100] %. Since ADR-0030 this is a FIRST-ORDER thermal input, not just
     *  an evaporation knob: under the default `Humidity` sky model it sets the vapour overhead and
     *  so how far the sky sits below the air (50 % → ~12 K at 26 °C; 20 % → ~16 K; 80 % → ~12 K at
     *  18 °C against ~16 K at 50 %). A profile that leaves it at 50 in a desert is now saying
     *  something about its sky as well as about its puddles.
     *
     *  DEBT(physics): it is CONSTANT through the day, and the conserved quantity is the dew point
     *  — real RH falls through the afternoon and rises overnight. Author a dew point instead; see
     *  `RS::Thermal::ResolveSky`. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather", meta = (ClampMin = "0.0", ClampMax = "100.0"))
    float Humidity_pct = 50.0f;

    /**
     * Air temperature (°C) at the given time of day (hours, wrapped to [0,24)):
     * `AirTemperatureCurve` verbatim if set; else `AirTemperatureMean_C +
     * AirTemperatureRange_C · DiurnalShapeCurve(t)` if a shape curve is set; else the parametric
     * cosine `AirTemperatureMean_C + (AirTemperatureRange_C/2)·cos(2π·(t − AirTemperaturePeakHour_h)/24)`.
     * @param TimeOfDay_Hours  Hour of the day; any finite value, wrapped to [0, 24).
     * @return Air temperature in °C.
     */
    UFUNCTION(BlueprintCallable, Category = "Thermal|Climate")
    float SampleAirTemperature_C(float TimeOfDay_Hours) const;

    /**
     * SampleAirTemperature_C with the mean, range and peak hour given rather than read from this
     * profile, so a runtime override (ADR-0048) can take their place. The curves are this profile's.
     * @param TimeOfDay_Hours  Hour of the day; any finite value, wrapped to [0, 24).
     * @param Mean_C           The daily mean air temperature, °C.
     * @param Range_C          The daily swing, peak to trough, °C.
     * @param PeakHour_h       The warmest hour (read by the parametric cosine only).
     * @return Air temperature in °C.
     */
    float SampleAirTemperatureWith_C(float TimeOfDay_Hours, float Mean_C, float Range_C, float PeakHour_h) const;
};

/**
 * FClimateBand — one row of a `UBandedClimateProfile` band-table: a world-space region
 * predicate paired with the climate profile that applies inside it.
 *
 * `Region` is a world-space AABB (UE5 `FBox` is double-precision). Because it bounds X, Y
 * AND Z at once, a single banded profile can express a desert→ocean X/Y gradient *and* an
 * altitude (Z) structure together — the capability the first-draft single-per-volume-axis
 * design could not (ADR-0018). The Z comparison is therefore done in double here, satisfying
 * ADR-0018 Condition 7's "Z-compare in double, not against the float ground cache."
 *
 * NOTE: the v1 band-table is authored directly in WORLD coordinates, so the altitude datum is
 * the world origin. A named/explicit datum field arrives with the (deferred) altitude-gradient
 * subclass, where it becomes load-bearing; for the band-table it is the world origin by
 * construction. (ADR-0018 Cond 7.)
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FClimateBand
{
    GENERATED_BODY()

    /** World-space AABB this band covers. Tests X/Y/Z together (double precision). A degenerate
     *  box (Min > Max on any axis) matches nothing and is logged at select time, once per region
     *  of the profile that holds it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Climate Field")
    FBox Region = FBox(ForceInit);

    /** The climate profile that applies inside `Region`. Null ⇒ the row is skipped. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Climate Field")
    TObjectPtr<UThermalClimateProfile> Profile;
};

// UBandedClimateProfile — the committed v1 authoring form of the ADR-0018 *climate field*: a
// climate profile evaluated as a piecewise-constant FUNCTION OF WORLD POSITION. It subclasses
// `UThermalClimateProfile`, so anywhere a profile is referenced (an `AWeatherEnvironmentVolume`'s
// `ClimateProfile`, the subsystem's `DefaultClimateProfile`) can hold a banded one transparently —
// no schema change to the volume.
//
// Evaluation (see `UThermalWorldSubsystem::EvaluateClimateAt`): the resolver picks the FIRST band
// whose `Region` contains the query point (author orders specific→general) and applies that band's
// inner profile. When no band matches, the banded profile's OWN base fields apply (it is itself a
// `UThermalClimateProfile`) — so an author can set a sensible scene-wide fallback on the asset and
// carve exceptions as bands.
//
// A plain `UThermalClimateProfile` is the constant base case (backward-compatible): it has no bands
// and `EvaluateClimateAt` applies it uniformly exactly as before. Continuous gradient / ICAO-lapse
// parametric forms are later additive subclasses behind the same seam (ADR-0018).
/** A climate profile that varies by world position: the first of its Bands whose region holds
 *  the point applies that band's profile, and outside every band this asset's own fields apply.
 *  Usable anywhere a climate profile is. */
UCLASS(BlueprintType)
class REALISTICSENSORS_API UBandedClimateProfile : public UThermalClimateProfile
{
    GENERATED_BODY()

public:
    /** Ordered band table. The first band whose `Region` contains the query point wins
     *  (specific→general authoring). Empty ⇒ behaves as a plain constant profile. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Climate Field")
    TArray<FClimateBand> Bands;

    /** Returns the inner profile of the first band containing `WorldPos`, or nullptr if none
     *  matches (caller then applies this profile's own base fields). Z-compare in double.
     *  Game thread only (it records which degenerate regions it has warned about).
     *  @param WorldPos  The query point, world cm; a point on a region's boundary is inside.
     *  @return The first matching band's profile; nullptr when none matches. Bands with no
     *          profile, or a degenerate region (a Warning, once per region of this profile
     *          object), are skipped. */
    const UThermalClimateProfile* SelectProfileAt(const FVector& WorldPos) const;

private:
    /** The degenerate band regions SelectProfileAt has warned about, so each is said once for this
     *  object's life (an editor session, for a loaded asset). Not saved. */
    mutable TArray<FBox> WarnedDegenerateRegions;
};
