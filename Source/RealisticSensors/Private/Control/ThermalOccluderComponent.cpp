#include "Control/ThermalOccluderComponent.h"

UThermalOccluderComponent::UThermalOccluderComponent()
{
    // Pure per-actor data — no per-frame work, no registry registration.
    PrimaryComponentTick.bCanEverTick = false;
}

float UThermalOccluderComponent::ComputeTransmissionFactor(float MeasuredChord_m, float ReferenceThickness_m) const
{
    const float T = FMath::Clamp(Transmissivity, 0.0f, 1.0f);

    // Short-circuit the endpoints — avoids pow() edge cases and the common
    // fully-opaque case (the default for tagged occluders that just want to
    // block, like RS_ThermalOccluder=0).
    if (T <= 0.0f) { return 0.0f; }
    if (T >= 1.0f) { return 1.0f; }

    float Chord_m;
    switch (ThicknessSource)
    {
    case EThermalOccluderThicknessSource::Flat:
        return T;  // thickness ignored entirely

    case EThermalOccluderThicknessSource::OverrideMeters:
        Chord_m = FMath::Max(ThicknessOverride_m, 0.0f);
        break;

    case EThermalOccluderThicknessSource::BoundsAuto:
    default:
        // Use the measured chord when there is one; otherwise the override
        // (whose near-zero default => ~unity factor for a one-sided sheet).
        Chord_m = (MeasuredChord_m > 0.0f) ? MeasuredChord_m : FMath::Max(ThicknessOverride_m, 0.0f);
        break;
    }

    if (Chord_m <= 0.0f) { return 1.0f; }

    const float Ref = FMath::Max(ReferenceThickness_m, KINDA_SMALL_NUMBER);
    return FMath::Pow(T, Chord_m / Ref);
}
