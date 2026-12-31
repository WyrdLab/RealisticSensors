#include "Control/ThermalEnvironment.h"
#include "Curves/CurveFloat.h"

float UThermalClimateProfile::SampleAirTemperature_C(float TimeOfDay_Hours) const
{
    return SampleAirTemperatureWith_C(TimeOfDay_Hours, AirTemperatureMean_C, AirTemperatureRange_C, AirTemperaturePeakHour_h);
}

float UThermalClimateProfile::SampleAirTemperatureWith_C(float TimeOfDay_Hours, float Mean_C, float Range_C,
                                                         float PeakHour_h) const
{
    // Wrap to [0, 24).
    float H = FMath::Fmod(TimeOfDay_Hours, 24.0f);
    if (H < 0.0f) { H += 24.0f; }

    // Mode 1: absolute air-temperature curve (°C vs hour) — used verbatim.
    if (AirTemperatureCurve)
    {
        return AirTemperatureCurve->GetFloatValue(H);
    }

    // Mode 2: a normalized diurnal *shape* (author so peak-to-trough ≈ 1, daily mean ≈ 0) scaled by
    // the range and offset by the mean — one "realistic clear-day" curve can then serve every climate
    // (only the amplitude/mean differ). The curve places the peak itself, so PeakHour_h is unused.
    if (DiurnalShapeCurve)
    {
        return Mean_C + Range_C * DiurnalShapeCurve->GetFloatValue(H);
    }

    // Mode 3 (default): parametric first-order cosine — peaks at AirTemperaturePeakHour_h, troughs 12 h later
    // (≈ near sunrise for a 15:00 peak — close enough for v1).
    // Ref: standard sinusoidal clear-day air-temperature approximation.
    // TODO(feature): swap this fallback for a hardcoded asymmetric two-piece profile (sinusoidal rise
    //   sunrise→peak, exponential-ish decay peak→next sunrise) — truer pre-dawn minimum; cf. ASHRAE
    //   Fundamentals clear-day profiles. (Or ship a Curve_DiurnalRealistic asset for Mode 2.)
    const float Phase = 2.0f * PI * (H - PeakHour_h) / 24.0f;
    return Mean_C + 0.5f * Range_C * FMath::Cos(Phase);
}

// ADR-0048: the runtime override set. One list of its fields, so IsEmpty, Merge, Clear and Describe
// cannot disagree about which fields there are.
#define RS_ENV_OVERRIDE_CLIMATE_FIELDS(X) \
    X(AirTemperatureMean_C) X(AirTemperatureRange_C) X(AirTemperaturePeakHour_h) X(ClearSkyModel) \
    X(ClearSkyTemperature_C) X(ConvectionCoefficient_W_per_m2K) X(SolarBulkGain_C) X(SolarSurfaceGain_C)
#define RS_ENV_OVERRIDE_WEATHER_FIELDS(X) \
    X(AirTemperature_C) X(Humidity_pct) X(CloudCover_frac) X(PrecipitationRate_mm_per_h) X(Wetness_frac) \
    X(WindVelocity_m_per_s)
#define RS_ENV_OVERRIDE_FIELDS(X) RS_ENV_OVERRIDE_CLIMATE_FIELDS(X) RS_ENV_OVERRIDE_WEATHER_FIELDS(X)

bool FThermalEnvOverrides::IsEmpty() const
{
#define RS_ENV_FIELD_SET(Name) if (Name.IsSet()) { return false; }
    RS_ENV_OVERRIDE_FIELDS(RS_ENV_FIELD_SET)
#undef RS_ENV_FIELD_SET
    return true;
}

FThermalEnvOverrides FThermalEnvOverrides::ClimateOnly() const
{
    FThermalEnvOverrides Out;
#define RS_ENV_FIELD_COPY(Name) Out.Name = Name;
    RS_ENV_OVERRIDE_CLIMATE_FIELDS(RS_ENV_FIELD_COPY)
#undef RS_ENV_FIELD_COPY
    return Out;
}

FThermalEnvOverrides FThermalEnvOverrides::WeatherOnly() const
{
    FThermalEnvOverrides Out;
#define RS_ENV_FIELD_COPY(Name) Out.Name = Name;
    RS_ENV_OVERRIDE_WEATHER_FIELDS(RS_ENV_FIELD_COPY)
#undef RS_ENV_FIELD_COPY
    return Out;
}

void FThermalEnvOverrides::Merge(const FThermalEnvOverrides& Other)
{
#define RS_ENV_FIELD_MERGE(Name) if (Other.Name.IsSet()) { Name = Other.Name; }
    RS_ENV_OVERRIDE_FIELDS(RS_ENV_FIELD_MERGE)
#undef RS_ENV_FIELD_MERGE
}

bool FThermalEnvOverrides::Clear(EThermalEnvOverrideField Field)
{
    switch (Field)
    {
#define RS_ENV_FIELD_CLEAR(Name) \
    case EThermalEnvOverrideField::Name: { const bool bWasSet = Name.IsSet(); Name.Reset(); return bWasSet; }
    RS_ENV_OVERRIDE_FIELDS(RS_ENV_FIELD_CLEAR)
#undef RS_ENV_FIELD_CLEAR
    }
    return false;
}

namespace
{
    FString DescribeOverrideValue(float V) { return FString::Printf(TEXT("%.3f"), V); }
    FString DescribeOverrideValue(const FVector& V) { return FString::Printf(TEXT("(%.3f,%.3f,%.3f)"), V.X, V.Y, V.Z); }
    FString DescribeOverrideValue(EClearSkyModel V)
    {
        return V == EClearSkyModel::Fixed ? FString(TEXT("Fixed")) : FString(TEXT("Humidity"));
    }
}

FString FThermalEnvOverrides::Describe() const
{
    FString Out;
#define RS_ENV_FIELD_DESCRIBE(Name) \
    if (Name.IsSet()) \
    { \
        Out += FString::Printf(TEXT("%s%s=%s"), Out.IsEmpty() ? TEXT("") : TEXT(", "), TEXT(#Name), \
                               *DescribeOverrideValue(Name.GetValue())); \
    }
    RS_ENV_OVERRIDE_FIELDS(RS_ENV_FIELD_DESCRIBE)
#undef RS_ENV_FIELD_DESCRIBE
    return Out.IsEmpty() ? FString(TEXT("(none)")) : Out;
}

TArray<FString> FThermalEnvOverrides::FieldNames()
{
    TArray<FString> Out;
#define RS_ENV_FIELD_NAME(Name) Out.Add(TEXT(#Name));
    RS_ENV_OVERRIDE_FIELDS(RS_ENV_FIELD_NAME)
#undef RS_ENV_FIELD_NAME
    return Out;
}

#undef RS_ENV_OVERRIDE_FIELDS
#undef RS_ENV_OVERRIDE_WEATHER_FIELDS
#undef RS_ENV_OVERRIDE_CLIMATE_FIELDS

const UThermalClimateProfile* UBandedClimateProfile::SelectProfileAt(const FVector& WorldPos) const
{
    // First-match-wins: author orders bands specific→general; the first containing band's profile
    // applies. FVector/FBox are double-precision in UE5, so the X/Y/Z containment — and in
    // particular the altitude (Z) compare — is done in double (ADR-0018 Cond 7), not against any
    // float ground cache.
    for (const FClimateBand& Band : Bands)
    {
        if (!Band.Profile) { continue; }
        // A degenerate region (Min > Max on any axis) can never contain a point; warn so a
        // mis-authored band is visible rather than silently inert (ADR-0018 Cond 7 "validate it").
        // ONCE per degenerate region of this profile object (testbed 2.1i): this runs per
        // GetEnvironmentAt, so warning on every call logged up to W·H lines per env-field bake. Per
        // REGION, not per process: a second bad band, or the band re-authored to another bad box, is
        // its own mistake and is said too; per profile object, because each asset is authored on
        // its own. Test: RealisticSensors.Thermal.ClimateBand.DegenerateWarnsOnce.
        if (Band.Region.Min.X > Band.Region.Max.X ||
            Band.Region.Min.Y > Band.Region.Max.Y ||
            Band.Region.Min.Z > Band.Region.Max.Z)
        {
            // Min and Max compared, never FBox::operator==: it calls ANY two boxes with IsValid 0
            // equal (UE 5.8 Box.h), so a second such region was never said (testbed 2.1i review).
            // Test: RealisticSensors.Thermal.ClimateBand.InvalidBoxesWarnApart.
            const bool bSaid = WarnedDegenerateRegions.ContainsByPredicate([&Band](const FBox& Said)
            {
                return Said.Min == Band.Region.Min && Said.Max == Band.Region.Max;
            });
            if (!bSaid)
            {
                WarnedDegenerateRegions.Add(Band.Region);
                UE_LOG(LogTemp, Warning,
                    TEXT("UBandedClimateProfile '%s': band region is degenerate (Min %s > Max %s) — it ")
                    TEXT("matches nothing. Check the authored bounds. (Once per region of this profile.)"),
                    *GetName(), *Band.Region.Min.ToString(), *Band.Region.Max.ToString());
            }
            continue;
        }
        if (Band.Region.IsInsideOrOn(WorldPos))
        {
            return Band.Profile;
        }
    }
    return nullptr;  // no band matched → caller applies this profile's own base fields
}
