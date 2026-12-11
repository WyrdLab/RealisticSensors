#pragma once

#include "CoreMinimal.h"
#include "Control/ThermalEnvironment.h"
#include "ThermalClimatePresets.generated.h"

/**
 * ThermalClimatePresets.h — a small library of `UThermalClimateProfile` subclasses whose
 * constructors set sensible, cited defaults for a few representative climates. To use one in the
 * editor: Content Browser → right-click → Miscellaneous → Data Asset → pick e.g.
 * `UThermalClimateProfile_TemperateSummer` → you get a `.uasset` pre-filled with that preset's
 * values, every field still editable. "From scratch" = create a plain `UThermalClimateProfile`
 * instead; "from a preset, then tweak" = create one of these and adjust.
 *
 * NOTE: once a `.uasset` instance exists its values are *serialized* — changing a constructor here
 * only affects *newly-created* instances, not existing ones. Presets shouldn't change much once
 * dialed in; if one does, re-create the affected `DA_Climate_*` asset(s) (~2 min).
 *
 * The numbers below are the canonical reference (this is the "documented table" — the assets are
 * just instances of it). Rules of thumb / sources are in the per-class `// Ref:` comments;
 * see also docs/adr/0004-environment-as-volumes.md and the original thermal repo's CONTEXT.md. (M3.10.7 follow-up.)
 *
 * Key relations used throughout:
 *   ClearSkyModel          — since ADR-0030 the sky is COMPUTED, not authored: every preset here
 *                            except Indoor keeps the default `Humidity`, so its sky follows that
 *                            preset's own live air temperature and `Humidity_pct`. The
 *                            `ClearSkyTemperature_C` lines below are therefore INERT on those
 *                            presets — kept, with their old values and their arithmetic, as the
 *                            record of what the constant used to be and as the value each would
 *                            fall back to if an author flipped the model to `Fixed`.
 *   ClearSkyTemperature_C  — `T_sky` below air depends on humidity: at 50 % RH the drop is ~12 K
 *                            at 26 °C air, ~16 K at 18 °C; at 20 % RH it is ~16 K at 35 °C.
 *                            Indoors / under glass ⇒ `Fixed` at the air temperature (glass is
 *                            LWIR-opaque — you radiate to the ceiling).
 *   Humidity_pct           — AUTHORED per preset since 2026-09-21 (owner's call), because ADR-0030
 *                            made it first-order: it sets the vapour overhead, so it sets how far
 *                            the sky sits below the air. Before that every preset ran at the
 *                            field's unexamined 50 % default, which cost `Desert` ~8 K of sky (its
 *                            authored −8 °C clear sky and its 50 % RH were saying opposite things,
 *                            and nothing read the humidity until ADR-0030 did).
 *                            WHO DECIDED WHAT: the owner's call was that presets should author a
 *                            humidity at all, and that Desert came first. The values and their
 *                            derivations are this session's; read each `Ref:` for the one below
 *                            it rather than treating the set as uniform, because it is NOT:
 *                              * `TemperateWinter`, `Desert`, `Overcast` — a 24-HOUR MEAN RH from
 *                                NOAA/NCEI's *U.S. Hourly Climate Normals 1981–2010*, computed by
 *                                this session from that product's `HLY-TEMP-NORMAL` and
 *                                `HLY-DEWP-NORMAL` at a named station and mid-month day via the
 *                                same Magnus form the sky model uses (`RH = 100·e_s(T_d)/e_s(T)`),
 *                                then rounded to the nearest station value.
 *                              * `TemperateSummer` — the same computation at FOUR stations, but
 *                                60 % is not any of them: it is a JUDGEMENT placed between two
 *                                climate families (humid-continental 66–68 %, dry-summer
 *                                Mediterranean 53 %) on the argument that a month's normal folds
 *                                rainy days into a preset that says "clear". Argued at its `Ref:`.
 *                              * `Indoor` — not climatology at all. A conditioned room is a
 *                                DESIGNED humidity, so its anchor is US EPA indoor guidance.
 *                            Each `Ref:` names its station with that station's own mean air and
 *                            diurnal range, so a reader can judge the match to the preset rather
 *                            than take the number on trust.
 *                            Endpoint: https://www.ncei.noaa.gov/access/services/data/v1
 *                            ?dataset=normals-hourly&stations=<GHCN id>&dataTypes=HLY-TEMP-NORMAL,
 *                            HLY-DEWP-NORMAL — opened 2026-09-21, values read from the response.
 *                            TODO(model): a preset should author a DEW POINT, not an RH. RH is not
 *                            conserved through the day — it falls through the afternoon and rises
 *                            overnight — so one constant RH over a swinging air temperature puts
 *                            too much vapour overhead at 14:00 and too little at 05:00. The dew
 *                            point IS roughly conserved, which is why the observed numbers above
 *                            had to be derived FROM dew points in the first place. Deliberately not
 *                            added now: it is a new field on the climate profile and on
 *                            `FThermalEnvironment`, it has to survive composition and blending like
 *                            the sky model does, and it wants its own measurement. See the
 *                            `DEBT(physics)` at `UThermalClimateProfile::Humidity_pct`.
 *   ConvectionCoefficient  — `h_c_natural` only (still-air baseline, ~3–5 W/m²K, buoyancy-driven).
 *                            The forced (wind) part is the solver's job at runtime, per M3.10.8 R10:
 *                            `h_c_effective = h_natural + 5·|WindVelocity_m_per_s − Actor.GetVelocity()|^0.8`.
 *                            Authors keep h_natural ≈ 4 and dial in the local breeze via `WindVelocity_m_per_s`.
 *   SolarBulkGain_C        — ΔT a black surface in *direct* sun at zenith reaches above air
 *                            ≈ `I_solar_peak / (h_c + h_r)`, `h_r ≈ 4εσT_m³ ≈ 5`; `I_peak` ≈
 *                            1000 W/m² temperate clear noon, ~1100 desert, ~500 low winter sun,
 *                            ~200 overcast. (Same scale for SolarSurfaceGain_C.) Whether a surface
 *                            *gets* it is geometric — the occlusion trace toward the sun.
 */

/** Temperate mid-latitude, clear summer day. */
UCLASS(BlueprintType, DisplayName = "Thermal Climate Profile (Temperate Summer)")
class REALISTICSENSORS_API UThermalClimateProfile_TemperateSummer : public UThermalClimateProfile
{
    GENERATED_BODY()
public:
    UThermalClimateProfile_TemperateSummer()
    {
        AirTemperatureMean_C            = 22.0f;   // climate normal — mid-latitude summer
        AirTemperatureRange_C           = 9.0f;    // typical mid-latitude clear-day DTR
        AirTemperaturePeakHour_h        = 15.0f;   // air lags solar noon ~3 h
        // INERT under the default Humidity model (ADR-0030): the sky here comes from the live air
        // + Humidity_pct, which at 22 °C / 60 % gives ε 0.841 and T_sky ≈ 9.48 °C at the mean —
        // 16.50 at the 26.5 °C afternoon peak and 2.74 at the 17.5 °C pre-dawn trough, a 13.8 K
        // swing where the constant had none. Kept as the old value, and as what `Fixed` would
        // use. (It read 7.8 / 14.6 / 1.3 while this preset ran at the 50 % field default; those
        // are the numbers ADR-0030 shipped, before it authored its own humidity below.)
        ClearSkyTemperature_C           = 8.0f;    // was: Swinbank — 0.0552·(295)^1.5 ≈ 280 K ≈ 7 °C
        // Ref: NOAA/NCEI U.S. Hourly Climate Normals 1981–2010, 15 July. Chicago O'Hare IL
        // (USW00094846) reads a 24-h mean RH of 67.6 % at mean air 23.8 °C / DTR 8.4, and Boston
        // MA (USW00014739) 65.7 % at 23.3 / 6.3 — both humid-continental. Sacramento CA
        // (USW00023232), a genuinely dry-summer Mediterranean climate, reads 53.0 % at 23.7 /
        // 17.7. 60 % is chosen BETWEEN those two families and is not either one's number: this
        // preset says "CLEAR summer day", and a month's normal averages the rainy days in with
        // the clear ones, so the clear-day value sits below the humid-continental figure. That
        // is a judgement about which days the preset describes, stated rather than hidden in a
        // rounding. At 22 °C it puts the mean clear sky at +9.48 °C (was +7.83 at RH 50).
        Humidity_pct                    = 60.0f;
        CloudCover_frac                 = 0.0f;
        SkyOpenness                     = 1.0f;    // open sky
        ConvectionCoefficient_W_per_m2K = 4.0f;    // pure natural; WindVelocity_m_per_s carries the breeze (M3.10.8 R10)
        WindVelocity_m_per_s            = FVector(1.5f, 0.0f, 0.0f);   // light breeze ~1.5 m/s ⇒ h_c_eff ≈ 11
        SolarBulkGain_C                 = 40.0f;   // Ref: ≈ 1000 / (h_c_eff + h_r) ≈ 1000/(11+5) ≈ 40 °C above air
        SolarSurfaceGain_C              = 40.0f;
    }
};

/** Temperate mid-latitude, cool/cloudy winter day. */
UCLASS(BlueprintType, DisplayName = "Thermal Climate Profile (Temperate Winter)")
class REALISTICSENSORS_API UThermalClimateProfile_TemperateWinter : public UThermalClimateProfile
{
    GENERATED_BODY()
public:
    UThermalClimateProfile_TemperateWinter()
    {
        AirTemperatureMean_C            = 3.0f;
        AirTemperatureRange_C           = 7.0f;    // smaller swing (short day, often cloud)
        AirTemperaturePeakHour_h        = 15.0f;
        ClearSkyTemperature_C           = -10.0f;  // INERT under Humidity (ADR-0030); was: Swinbank ~−20 dry-clear
        // Ref: NOAA/NCEI U.S. Hourly Climate Normals 1981–2010, 15 January. Seattle-Tacoma WA
        // (USW00024233) reads a 24-h mean RH of 79.9 % at mean air 5.5 °C / DTR 3.1 — the closest
        // match in the set to this preset's COOL-AND-CLOUDY shape (a damped DTR is the signature
        // of the cloud this preset carries at 0.3). Chicago O'Hare IL (USW00094846) brackets it
        // at 74.0 % / −4.8 °C, and Washington DC National (USW00013743) reads 60.6 % at 1.6 °C —
        // a CLEAR, dry continental winter, which is the climate this preset is not. 80 %.
        // Note it is inert on the one shipped asset: `DA_Climate_TemperateWinter` serialises
        // `ClearSkyModel = Fixed` for S12's radiometric sky (ADR-0030 decision 3), so this RH
        // reaches only a NEWLY created asset of this class.
        Humidity_pct                    = 80.0f;
        CloudCover_frac                 = 0.3f;    // winter is often partly cloudy — damps radiative cooling
        SkyOpenness                     = 1.0f;
        ConvectionCoefficient_W_per_m2K = 4.0f;    // pure natural (M3.10.8 R10)
        WindVelocity_m_per_s            = FVector(3.0f, 0.0f, 0.0f);   // winters are windier ⇒ h_c_eff ≈ 16
        SolarBulkGain_C                 = 20.0f;   // Ref: low sun ⇒ I_peak ~500 ⇒ ~500/(16+5)
        SolarSurfaceGain_C              = 20.0f;
    }
};

/** Hot, very dry, big diurnal swing — desert / arid. */
UCLASS(BlueprintType, DisplayName = "Thermal Climate Profile (Desert)")
class REALISTICSENSORS_API UThermalClimateProfile_Desert : public UThermalClimateProfile
{
    GENERATED_BODY()
public:
    UThermalClimateProfile_Desert()
    {
        AirTemperatureMean_C            = 28.0f;
        AirTemperatureRange_C           = 20.0f;   // dry air + clear skies ⇒ huge DTR (often 20–25 °C)
        AirTemperaturePeakHour_h        = 15.0f;
        // INERT under Humidity (ADR-0030), and its old value is what forced the RH below: −8 °C
        // was authored for a VERY DRY sky while the humidity sat at the unexamined 50 % default,
        // and the two were saying opposite things. Nothing noticed until ADR-0030 made the sky
        // read the humidity.
        ClearSkyTemperature_C           = -8.0f;   // was: very low humidity ⇒ a big drop below air
        // Ref: NOAA/NCEI U.S. Hourly Climate Normals 1981–2010. Las Vegas NV (USW00023169),
        // 15 July, reads a 24-h mean RH of 19.2 % at mean air 33.7 °C / DTR 11.6; Phoenix Sky
        // Harbor AZ (USW00023183) reads 16.3 % on 15 June (pre-monsoon, DTR 13.7) and 28.1 % on
        // 15 July — the July figure is MONSOON moisture, which is why the June day is the one
        // that describes "hot, very dry, big diurnal swing". 20 % is the rounded Las Vegas
        // value and sits inside that 16–28 % spread at the dry end the preset asks for. It
        // takes the mean clear sky from +16.96 °C (the 50 % default) to **+9.12** — an 18.9 K
        // depression instead of 11.0, and much nearer what the authored −8 was reaching for.
        Humidity_pct                    = 20.0f;
        CloudCover_frac                 = 0.0f;
        SkyOpenness                     = 1.0f;
        ConvectionCoefficient_W_per_m2K = 4.0f;    // pure natural (M3.10.8 R10)
        WindVelocity_m_per_s            = FVector(2.5f, 0.0f, 0.0f);   // afternoon thermals ⇒ h_c_eff ≈ 14
        SolarBulkGain_C                 = 50.0f;   // Ref: I_peak ~1100, very clear ⇒ ~1100/(14+5)
        SolarSurfaceGain_C              = 50.0f;
    }
};

/** Conditioned interior (HVAC) — flat air temperature, no sky window. A surface in here only sees
 *  direct sun where the geometry lets it (a skylight / window gap = no roof above that spot) — and
 *  *then* it can get very hot (low h_c carries little heat away, no LWIR loss: the parked-car effect),
 *  which is why the solar gains stay high, not zeroed. */
UCLASS(BlueprintType, DisplayName = "Thermal Climate Profile (Indoor / HVAC)")
class REALISTICSENSORS_API UThermalClimateProfile_Indoor : public UThermalClimateProfile
{
    GENERATED_BODY()
public:
    UThermalClimateProfile_Indoor()
    {
        AirTemperatureMean_C            = 21.0f;   // HVAC setpoint
        AirTemperatureRange_C           = 1.0f;    // ~flat (slight day/night drift)
        AirTemperaturePeakHour_h        = 15.0f;
        // ADR-0030 decision 3: the ONE preset that is `Fixed`, and not for compatibility — there
        // is no atmosphere in here to compute. The "sky" is a ceiling at the HVAC setpoint, so
        // the authored number IS the physics and a humidity form would be the wrong instrument.
        // (CloudCover_frac is 0, so the cloud term is the identity and this value comes back exactly.)
        ClearSkyModel                   = EClearSkyModel::Fixed;
        ClearSkyTemperature_C           = 21.0f;   // = air — glass is LWIR-opaque, you radiate to the ceiling
        // Ref: US EPA, *Mold Course* Chapter 2, Lesson 3 (Humidity), opened 2026-09-21:
        // "Indoor relative humidity (RH) should be kept below 60 percent -- ideally between 30
        // percent and 50 percent, if possible." 45 % is the middle of that recommended band —
        // a CONDITIONED interior is a designed humidity, not a climate, so the anchor is the
        // design guideline and not a station normal like the four outdoor presets above.
        // It does not touch this preset's sky, which is `Fixed` by construction; it is authored
        // so that evaporation, wetting and any later dew-point work see a room and not a
        // half-saturated outdoors, and so that flipping this profile to `Humidity` for a
        // deliberate reason does not silently import the 50 % default.
        Humidity_pct                    = 45.0f;
        CloudCover_frac                 = 0.0f;    // n/a
        SkyOpenness                     = 0.0f;    // interior — no sky exchange (per-object svf clamps it anyway)
        ConvectionCoefficient_W_per_m2K = 4.0f;    // still room air (no wind indoors)
        WindVelocity_m_per_s            = FVector::ZeroVector;          // ⇒ h_c_eff = h_natural = 4
        SolarBulkGain_C                 = 50.0f;   // Ref: ≈ 1000/(4+5) ⇒ ~110 °C extreme; 50 = a sunlit windowsill ~50–60 °C
        SolarSurfaceGain_C              = 50.0f;
    }
};

/** Overcast temperate day — heavy cloud, so the cloud term raises sky emissivity toward 1 and the
 *  effective sky closes to within ~3.7 K of the air (little radiative cooling, where a clear sky at
 *  the same air and humidity would be 11.4 K below), while insolation is diffuse-only (small solar
 *  gain). NOTE: n = 0.85 is NOT full overcast — a solid low deck (n = 1) lands ~2.4 K below air.
 *  (Those three figures are at this preset's own 19 °C mean and its authored RH 80; they were 4.9 /
 *  15.6 / 3.2 K while it ran at the 50 % default.) */
UCLASS(BlueprintType, DisplayName = "Thermal Climate Profile (Overcast)")
class REALISTICSENSORS_API UThermalClimateProfile_Overcast : public UThermalClimateProfile
{
    GENERATED_BODY()
public:
    UThermalClimateProfile_Overcast()
    {
        AirTemperatureMean_C            = 19.0f;   // overcast days run a bit cool
        AirTemperatureRange_C           = 5.0f;    // cloud damps the swing
        AirTemperaturePeakHour_h        = 15.0f;
        ClearSkyTemperature_C           = 8.0f;    // INERT under the default Humidity model (ADR-0030); the old constant
        // Ref: NOAA/NCEI U.S. Hourly Climate Normals 1981–2010, 15 July. Astoria OR
        // (USW00094224) reads a 24-h mean RH of 80.7 % at mean air 15.8 °C / DTR 6.2 — a marine
        // overcast, and the DTR is the tell: this preset authors 5.0 for the same reason (cloud
        // damps the swing), so the two describe the same kind of day. 80 %.
        Humidity_pct                    = 80.0f;
        CloudCover_frac                 = 0.85f;   // ⇒ ε 0.853 → 0.951, T_sky ≈ 15.33 °C at the 19 °C mean (clear at RH 80: 7.58)
        SkyOpenness                     = 1.0f;
        ConvectionCoefficient_W_per_m2K = 4.0f;    // pure natural (M3.10.8 R10)
        WindVelocity_m_per_s            = FVector(3.0f, 0.0f, 0.0f);   // often breezy ⇒ h_c_eff ≈ 16
        SolarBulkGain_C                 = 10.0f;   // Ref: diffuse-only I ~150–300 W/m² ⇒ small ΔT
        SolarSurfaceGain_C              = 10.0f;
    }
};
