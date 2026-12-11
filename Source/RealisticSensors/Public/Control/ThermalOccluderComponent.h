#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "ThermalOccluderComponent.generated.h"

/**
 * EThermalOccluderThicknessSource
 *
 * How the path length through this occluder is determined when discounting
 * radiative transfer that crosses it.
 *   - Flat: ignore thickness entirely. The line-of-sight factor is exactly
 *     `Transmissivity` regardless of how much of the occluder a ray crosses.
 *     Use for "this surface transmits 30%, period."
 *   - BoundsAuto (default): estimate the chord the ray cuts through the
 *     occluder's bounding box (its thinnest world-aligned dimension) and apply
 *     `Transmissivity ^ (chord_m / ReferenceThickness_m)` — a thicker slab of
 *     the same material attenuates more, matching exponential extinction. A
 *     near-flat occluder yields a ~zero chord and so falls back to
 *     `ThicknessOverride_m`, whose near-zero default makes a one-sided sheet
 *     effectively transparent until a real thickness is supplied.
 *   - OverrideMeters: use `ThicknessOverride_m` as the chord, regardless of
 *     what the geometry would imply.
 *
 * `ReferenceThickness_m` (the slab thickness the author's `Transmissivity` is
 * calibrated to) is a fixed 1.0 m convention — "transmissivity is per metre."
 * It is supplied by the world subsystem at evaluation time, not stored here.
 */
UENUM(BlueprintType)
enum class EThermalOccluderThicknessSource : uint8
{
    Flat            UMETA(DisplayName = "Flat (factor = Transmissivity)"),
    BoundsAuto      UMETA(DisplayName = "Bounds Auto (chord from bounds)"),
    OverrideMeters  UMETA(DisplayName = "Override (explicit metres)")
};

/**
 * UThermalOccluderComponent
 *
 * Marks an actor as attenuating thermal radiation that passes through it along
 * a line of sight between two `UThermalObjectComponent`s. Has no transform —
 * it is pure per-actor data, discovered by the world subsystem's per-pair
 * occlusion traces (it does not register with any registry).
 *
 * Default for actors with NEITHER this component NOR an `RS_ThermalOccluder=`
 * tag: fully opaque to thermal radiation (a trace that hits such an actor
 * zeroes the pair). Uncharacterised scene geometry blocks heat — the
 * conservative default. Add this component (or the tag) to make an actor
 * partially or fully transmissive.
 *
 * Tag shorthand (synthesised by `UThermalWorldSubsystem::RescanActorForThermalTags`):
 *   RS_ThermalOccluder=<transmissivity>                 -> ThicknessSource = BoundsAuto
 *   RS_ThermalOccluder=<transmissivity>,<thickness_m>   -> ThicknessSource = OverrideMeters
 * `Flat` mode is available only via the explicit component.
 *
 * Phase C (M3.10.4) consumes this in `UThermalWorldSubsystem::StepODE`'s
 * radiation term. The per-pixel shader path stays actor-uniform in v1 (S-a);
 * per-pixel mesh-distance-field occlusion (S-b) is queued.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UThermalOccluderComponent : public UActorComponent
{
    GENERATED_BODY()

public:
    UThermalOccluderComponent();

    /** Fraction of thermal radiation that passes through a `ReferenceThickness`
     *  (1.0 m) slab of this occluder. 0 = fully opaque (concrete, metal, brick
     *  — also the implicit default for untagged actors). 1 = thermally
     *  invisible (a trigger volume, a gameplay-only blocking volume). 0.3 = a
     *  thin participating medium (gauze, smoke, thin plastic sheet). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Occlusion",
        meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float Transmissivity = 0.0f;

    /** How the path length through this occluder is measured for the
     *  Beer-Lambert thickness discount. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Occlusion")
    EThermalOccluderThicknessSource ThicknessSource = EThermalOccluderThicknessSource::BoundsAuto;

    /** Path length in metres used when `ThicknessSource == OverrideMeters`, and
     *  the fallback when `ThicknessSource == BoundsAuto` but the geometry has no
     *  measurable chord (a one-sided sheet). The near-zero default makes such a
     *  sheet effectively transparent unless a real thickness is supplied. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Occlusion",
        meta = (ClampMin = "0.0"))
    float ThicknessOverride_m = 0.001f;

    /**
     * Effective line-of-sight transmission factor [0..1] for a ray that cut a
     * `MeasuredChord_m` chord through this occluder's bounding box.
     *   Flat           -> Transmissivity
     *   BoundsAuto      -> Transmissivity ^ (chord / Ref), chord from the trace
     *                       (falls back to ThicknessOverride_m if chord <= 0)
     *   OverrideMeters  -> Transmissivity ^ (ThicknessOverride_m / Ref)
     * `ReferenceThickness_m` is the caller-supplied calibration length (1.0 m).
     * Opaque (Transmissivity == 0) short-circuits to 0; fully clear
     * (Transmissivity == 1) short-circuits to 1.
     * Transmissivity is clamped to [0,1] first; a thickness that comes out <= 0 gives 1.
     * @param MeasuredChord_m       The chord the ray cut through the bounds, m
     *                              (BoundsAuto only).
     * @param ReferenceThickness_m  The calibration length, m; floored at
     *                              KINDA_SMALL_NUMBER.
     * @return The transmission factor, 0..1.
     */
    float ComputeTransmissionFactor(float MeasuredChord_m, float ReferenceThickness_m) const;
};
