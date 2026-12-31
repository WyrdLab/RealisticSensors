#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Volume.h"
#include "Control/ThermalEnvironment.h"   // EPrecipitationType (and forward-friendly bedrock include)
#include "WeatherEnvironmentVolume.generated.h"

class UThermalClimateProfile;
class UArrowComponent;
class AWindDirectionalSource;

// AWeatherEnvironmentVolume — a placed brush volume that scopes the
// "air & sky environment" + weather state over a region (air temperature /
// climate profile / cloud cover / sky temperature / sky openness / wind /
// convection / solar gains / precipitation / humidity).
// Renamed from AThermalEnvironmentVolume in R14 (M3.10.12): the volume is now
// the spatial carrier for weather state too (rain in the courtyard but not in
// the hangar), not just thermal scalars — see ADR-0011 weather-is-spatial.
//
// Shaped like `APostProcessVolume`: a `Priority`, a `bUnbound` flag
// (default `false` — `true` means "ignore my geometry, apply everywhere"), and
// an optional `BlendRadius_cm` (applied by GetSpatialWeight: a linear ramp outside the brush). Self-registers with
// `UThermalWorldSubsystem` on `BeginPlay` / unregisters on `EndPlay`.
//
// Resolution (`UThermalWorldSubsystem::GetEnvironmentAt(point)`): the subsystem's
// `DefaultClimateProfile` is the always-present bedrock; then every `bUnbound`
// volume and every bounded volume whose brush contains the point is applied in
// ascending `Priority` (higher overwrites); a volume in its BlendRadius_cm skirt is blended in by
// its weight. Each volume contributes its whole `ClimateProfile`, except the fields its bInherit_*
// flags take from the outer stack (ADR-0018 Cond 4), and then its bOverride_* fields (ADR-0004).
//
// An environment volume is about *air/sky you convect & exchange longwave with*;
// a `UThermalObjectComponent` source is a *radiating body* — both can coexist (a
// furnace room = a hot air volume + the furnace as an `RS_ThermalSource=`).
//
// See docs/adr/0004-environment-as-volumes.md. (M3.10.7.)
/** A placed volume that sets the air, sky and weather over a region. Volumes apply over the bedrock
 *  DefaultClimateProfile in ascending Priority: each its ClimateProfile, then its bInherit_* and
 *  bOverride_* fields. BlendRadius_cm softens its edge; bUnbound applies it everywhere. */
UCLASS()
class REALISTICSENSORS_API AWeatherEnvironmentVolume : public AVolume
{
    GENERATED_BODY()

public:
    AWeatherEnvironmentVolume();

    /** Higher = applied later = wins where volumes overlap (PPV convention). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal Environment")
    float Priority = 0.0f;

    /** When true, this volume affects the whole scene, ignoring its brush
     *  geometry (and `BlendRadius`). Default false (PPV convention) — flip exactly
     *  one volume to true if you want a non-bedrock world default; everything else
     *  stays a bounded region (no "nested unbound": an unbound volume's geometry is
     *  meaningless). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal Environment")
    bool bUnbound = false;

    /** Soft-boundary falloff distance just outside the brush, in world units (cm).
     *  0 = hard boundary. Applied by GetSpatialWeight: full weight inside the brush,
     *  falling linearly to zero BlendRadius_cm outside it (a doorway is a ramp, not a
     *  step); approximate under non-uniform actor scale (see GetSpatialWeight). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal Environment",
        meta = (ClampMin = "0.0", EditCondition = "!bUnbound"))
    float BlendRadius_cm = 0.0f;

    /** The climate profile this volume applies in its region (the diurnal
     *  air-temperature shape + the value bundle). If null, this volume contributes
     *  only its bOverride_X fields, and every other parameter falls through to the next-lower
     *  volume / the bedrock.
     *  A volume can tweak single values off its profile without a derived asset
     *  through the per-parameter inline `bOverride_X` flags below (PPV-style): wind,
     *  air temperature, precipitation intensity and humidity. A field with no flag is the
     *  profile's. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal Environment")
    TObjectPtr<UThermalClimateProfile> ClimateProfile;

    // ---------------- Per-field inherit (ADR-0018 Cond 4, M3.10.14 slice 2a) ----------------
    //
    // Composition is DICTATE-BY-DEFAULT, INHERIT-BY-FLAG: a volume's ClimateProfile dictates the
    // whole environment (the topmost containing volume wins), EXCEPT for fields whose bInherit_*
    // flag is set — those FALL BACK TO THE OUTER STACK (the value the lower-priority volumes / the
    // bedrock already resolved at this point). This inverts the old all-or-nothing (null profile =
    // inherit all / set profile = dictate all) into per-field control. All flags false (the default)
    // ⇒ today's dictate-all behaviour, byte-identical.
    //
    // The load-bearing case is a weather FRONT that dictates precipitation but flag-inherits air
    // temperature, so the rain-vs-snow phase keys off the climate's altitude-varying temp underneath
    // and the snow-line can emerge (ADR-0018). A null-profile volume already inherits everything (it
    // dictates nothing), so these flags matter only when the volume DOES set a ClimateProfile.

    /** When true, air temperature falls back to the outer stack instead of this volume's profile —
     *  the snow-line enabler (a front dictates precip, inherits the climate's air temp). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal Environment|Inherit")
    bool bInherit_AirTemperature = false;

    /** When true, the sky group (clear-sky temperature, sky openness, cloud cover) falls back to the
     *  outer stack instead of this volume's profile. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal Environment|Inherit")
    bool bInherit_Sky = false;

    // ---------------- Wind override (PPV-style, M3.10.8 follow-up) ----------------
    //
    // The first inline per-parameter override on the volume. Motivation: wind is the only field
    // that (a) varies a lot per region (windbreak, tunnel, courtyard, leeward), (b) has a UE-native
    // authoring concept (`AWindDirectionalSource`, shared with foliage), and (c) benefits from a
    // rotate-in-level gizmo. Other params stay on the profile (live propagation from asset →
    // resolver); the volume's `ClimateProfile` reference is unchanged. If a second field develops
    // the same three needs, copy this pattern (or refactor the set into a struct then).

    /** When true, this volume's wind (resolved from `WindActor` if set, else `WindVelocityLocal_m_per_s`) takes
     *  precedence over the climate profile's wind. False ⇒ wind falls through to the profile. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal Environment|Wind")
    bool bOverride_Wind = false;

    /** Wind velocity in the volume's **local space**, m/s. Transformed to world by the volume's
     *  transform at resolve time — so rotating the volume in-level rotates the wind direction
     *  with it (matching the on-volume arrow gizmo). Consumed only when `bOverride_Wind=true` and
     *  `WindActor` is null. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal Environment|Wind",
        meta = (EditCondition = "bOverride_Wind && WindActor.IsNull()"))
    FVector WindVelocityLocal_m_per_s = FVector::ZeroVector;

    /** Optional link to a UE `AWindDirectionalSource` — when set (and `bOverride_Wind`), the
     *  resolved wind is `Actor->Speed · Actor->GetForwardVector() · WindUnitScale` (live, world
     *  space; no volume-relative transform — the actor owns its own world direction). Lets foliage
     *  and thermal share one wind source. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal Environment|Wind",
        meta = (EditCondition = "bOverride_Wind"))
    TSoftObjectPtr<AWindDirectionalSource> WindActor;

    /** Multiplier from UE wind `Speed` to m/s for thermal forced convection — decouples the
     *  thermal response from foliage tuning of the same actor. Ignored unless `WindActor` is set. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal Environment|Wind",
        meta = (ClampMin = "0.0", EditCondition = "bOverride_Wind && !WindActor.IsNull()"))
    float WindUnitScale = 1.0f;

    /** Editor-only arrow gizmo showing the resolved wind direction at the volume centroid. Visible
     *  only when `bOverride_Wind=true` AND `WindActor` is null (the UE actor case has its own
     *  scene gizmo). Direction = the volume's local +X rotated by the local `WindVelocityLocal_m_per_s` (so the
     *  arrow follows the volume's rotation and the FVector's authored direction). */
    UPROPERTY()
    TObjectPtr<UArrowComponent> WindArrow;

    // ---------------- Weather overrides (R14 / M3.10.12) ----------------
    //
    // Per-parameter PPV-style overrides for the volume's weather fields. Each field falls through
    // to the climate profile when its bOverride_* is false; when true, the volume's value wins
    // (highest-priority containing volume's override is the one that takes effect — same stack
    // semantics as Wind). Useful for "world rain, hangar interior dry." Field semantics: see FThermalEnvironment / UThermalClimateProfile.

    // No precipitation *phase* override: rain↔snow is emergent (synthesised from the composed air
    // temperature in GetEnvironmentAt — ADR-0018 Cond 9). A volume dictates precip PRESENCE
    // (bOverride_PrecipitationRate) and — to make a cold front that turns the same precip to
    // snow — its air temperature (bOverride_AirTemperature).

    /** Dictate the air temperature inside this volume (ADR-0018 slice 3). Composes with the slice-2a
     *  inherit flags and the slice-2b soft edge: a front that dictates a colder air mass turns falling
     *  precip to snow without ever choosing the phase. Distinct from bInherit_AirTemperature (which
     *  pulls the OUTER climate temp through); set at most one. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather", meta = (InlineEditConditionToggle))
    bool bOverride_AirTemperature = false;
    /** The air temperature inside this volume, °C, at every hour, while bOverride_AirTemperature is
     *  on. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather",
        meta = (ClampMin = "-90", ClampMax = "70", EditCondition = "bOverride_AirTemperature"))
    float AirTemperature_C = 20.0f;

    /** Use PrecipitationRate_mm_per_h below inside this volume, instead of its profile's value (with no profile,
     *  the outer stack's). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather", meta = (InlineEditConditionToggle))
    bool bOverride_PrecipitationRate = false;
    /** Precipitation rate inside this volume, mm/h. Above 0 means precipitation is falling, as snow
     *  or rain by the air temperature; 0 = none. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather",
        meta = (ClampMin = "0.0", EditCondition = "bOverride_PrecipitationRate"))
    float PrecipitationRate_mm_per_h = 0.0f;

    /** Use Wetness_frac below inside this volume, instead of its profile's value (with no profile,
     *  the outer stack's). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather", meta = (InlineEditConditionToggle))
    bool bOverride_Wetness = false;
    /** How wet surfaces are inside this volume, set by hand: 0 dry whatever rains, 1 wholly wet, held
     *  there. -1: the rain wets them and they dry (RS ADR-0066). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather",
        meta = (ClampMin = "-1.0", ClampMax = "1.0", EditCondition = "bOverride_Wetness"))
    float Wetness_frac = -1.0f;

    /** Use Humidity_pct below inside this volume, instead of its profile's value (with no profile,
     *  the outer stack's). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather", meta = (InlineEditConditionToggle))
    bool bOverride_Humidity = false;
    /** Relative humidity inside this volume, %, 0 to 100. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Weather",
        meta = (ClampMin = "0.0", ClampMax = "100.0", EditCondition = "bOverride_Humidity"))
    float Humidity_pct = 50.0f;

#if WITH_EDITOR
    virtual void PostEditChangeProperty(struct FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

    /** Resolved wind velocity at this volume in **world** space, m/s — `WindActor` if set, else
     *  the local `WindVelocityLocal_m_per_s` transformed by the actor transform. Caller decides whether to use
     *  it (only relevant when `bOverride_Wind` is true).
     *  @return The wind, m/s: with a WindActor that has a wind component, its forward vector times
     *          Speed · WindUnitScale (the scale floored at 0); else `WindVelocityLocal_m_per_s` rotated by the
     *          actor's rotation, its scale ignored. */
    FVector GetResolvedWindWorld_m_per_s() const;

    /** True if `WorldPoint` is inside this volume's brush. Used by
     *  `UThermalWorldSubsystem::GetEnvironmentAt`. We can't use `AVolume::EncompassesPoint`
     *  because it routes through the brush component's *collision* geometry, which this volume
     *  disables (a pure data volume, like `APostProcessVolume`) — so instead this does an
     *  oriented-bounding-box test: transform the point into the brush's local space (dividing
     *  out the actor's rotation/scale) and check the brush's local-space bounds.
     *  @param WorldPoint  The point, world cm.
     *  @return True when it is inside or on the brush's local bounds; false with no brush
     *          component. */
    bool ContainsPoint(const FVector& WorldPoint) const;

    /** Soft-edge spatial weight at `WorldPoint`, [0,1] (ADR-0018 slice 2b). 1 for an unbound volume
     *  or any point inside the brush; for a bounded volume with `BlendRadius_cm > 0`, ramps linearly
     *  from 1 at the brush surface to 0 at `BlendRadius_cm` outside; 0 beyond (and 0 for a bounded
     *  volume with `BlendRadius_cm == 0` outside the brush — a hard edge, today's behaviour).
     *  The resolver multiplies a volume's contribution by this weight before blending, so existing
     *  stages (all `BlendRadius_cm == 0`) are unaffected (weight is exactly 1 inside, 0 outside).
     *  A NaN `BlendRadius_cm` is a hard edge, and a point whose distance is NaN gets 0 (no influence;
     *  until testbed 2.1i a NaN gave full weight outside the brush).
     *  @param WorldPoint  The point, world cm.
     *  @return The weight, 0..1; 0 for a bounded volume with no brush component. */
    float GetSpatialWeight(const FVector& WorldPoint) const;

    /** Pure ramp: weight from a point's distance JUST OUTSIDE the brush. 1 at distance 0 (the brush
     *  surface), 0 at `BlendRadius_cm` and beyond; `BlendRadius_cm <= 0` ⇒ 0 (hard edge). Factored
     *  out so the ramp is testable without brush geometry (the OBB distance lives in GetSpatialWeight).
     *  @param DistOutside_cm  Distance outside the brush, cm; a negative one gives 1 when
     *                         BlendRadius_cm > 0; NaN gives 0.
     *  @param BlendRadius_cm  The skirt width, cm.
     *  @return 1 - DistOutside_cm / BlendRadius_cm, clamped to [0,1]; 0 when BlendRadius_cm <= 0 or
     *          NaN, and 0 when the ramp value is NaN (FMath::Clamp(NaN, 0, 1) would be 1). */
    static float EdgeWeightFromDistanceOutside(float DistOutside_cm, float BlendRadius_cm);

protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
};
