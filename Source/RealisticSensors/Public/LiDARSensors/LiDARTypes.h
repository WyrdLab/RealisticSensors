#pragma once

#include "CoreMinimal.h"
#include "LiDARTypes.generated.h"

// ============================================================================
// Scan Mode
// ============================================================================

/**
 * EScanMode
 *
 * Determines how the sensor distributes beams across frames.
 *
 * Rotating:       Continuous mechanical rotation. Each frame captures an angular
 *                 slice. Sweep completes when rotation wraps 360 degrees.
 *                 (Velodyne VLP-16, Ouster OS1, Hesai XT32)
 *
 * SolidState:     Fixed FOV, full coverage every frame. No rotation state.
 *                 Every frame is a complete sweep.
 *                 (iPhone dToF, Hesai QT128, Innoviz Two)
 *
 * NonRepetitive:  Coverage accumulates over an integration period. Beam pattern
 *                 advances each frame (Lissajous/spiral). Sweep completes when
 *                 IntegrationPeriod elapses.
 *                 (Livox Mid-360, Livox Avia)
 */
UENUM(BlueprintType)
enum class EScanMode : uint8
{
    Rotating        UMETA(DisplayName = "Rotating (Mechanical)"),
    SolidState      UMETA(DisplayName = "Solid State (Flash)"),
    NonRepetitive   UMETA(DisplayName = "Non-Repetitive (Livox-style)")
};

// ============================================================================
// Scan Configuration
// ============================================================================

/**
 * FLiDARScanConfig
 *
 * Defines the LiDAR scan geometry and timing.
 * Configurable per-instance or via presets (VLP-16, OS1-64, etc.).
 *
 * UNITS:
 *   Angles: degrees
 *   Distances: centimeters (Unreal units)
 *   Frequencies: Hz
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FLiDARScanConfig
{
    GENERATED_BODY()

    /** Scan mode determines beam distribution and sweep behavior. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR")
    EScanMode ScanMode = EScanMode::Rotating;

    /** Number of vertical laser channels. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR",
        meta = (ClampMin = "1", ClampMax = "512"))
    int32 Channels = 16;

    /** Upper bound of vertical FOV in degrees (positive = above horizon). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR",
        meta = (ClampMin = "-90.0", ClampMax = "90.0"))
    float UpperFOV = 15.0f;

    /** Lower bound of vertical FOV in degrees (negative = below horizon). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR",
        meta = (ClampMin = "-90.0", ClampMax = "90.0"))
    float LowerFOV = -15.0f;

    /** Horizontal field of view in degrees, centred on forward: SolidState and NonRepetitive only.
     *  Rotating ignores it and always sweeps the full 360 degrees. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR",
        meta = (ClampMin = "1.0", ClampMax = "360.0"))
    float HorizontalFOV = 360.0f;

    /** Rotation frequency in Hz (Rotating mode only). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR",
        meta = (ClampMin = "0.1", ClampMax = "50.0",
                EditCondition = "ScanMode == EScanMode::Rotating",
                EditConditionHides))
    float RotationFrequency = 10.0f;

    /** Integration period in seconds. NonRepetitive: a sweep completes after this duration.
     *  NonRepetitive and SolidState: a frame fires at most PointsPerSecond x this many rays (its
     *  slice is capped here), so it limits SolidState too, where the editor hides it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR",
        meta = (ClampMin = "0.01", ClampMax = "5.0",
                EditCondition = "ScanMode == EScanMode::NonRepetitive",
                EditConditionHides))
    float IntegrationPeriod = 0.1f;

    /** Rays fired per second, across all channels: a frame fires this x its interval (Rotating and
     *  SolidState: rounded down to a multiple of Channels, at least one per channel). Only hits
     *  become points. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR",
        meta = (ClampMin = "1000"))
    int32 PointsPerSecond = 300000;

    /** Maximum detection range in cm. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR",
        meta = (ClampMin = "100.0"))
    float MaxRange = 10000.0f;  // 100m

    /** Minimum detection range in cm. Points closer are ignored. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR",
        meta = (ClampMin = "0.0"))
    float MinRange = 50.0f;  // 0.5m

    // Derived helpers
    /** The vertical field of view.
     *  @return UpperFOV - LowerFOV, degrees; negative when LowerFOV is above UpperFOV (not
     *          clamped). */
    float GetVerticalFOV() const { return UpperFOV - LowerFOV; }
    /** The angle between neighbouring channels.
     *  @return GetVerticalFOV() / (Channels - 1), degrees; 0 when Channels <= 1. */
    float GetVerticalResolution() const
    {
        return Channels > 1 ? GetVerticalFOV() / (Channels - 1) : 0.0f;
    }
    /** How many points one capture fires.
     *  @param DeltaTime  The capture's interval, seconds.
     *  @return PointsPerSecond * DeltaTime rounded to the nearest integer (a negative DeltaTime
     *          gives a negative count); the sensor writes a frame with no points for <= 0. */
    int32 GetPointsPerFrame(float DeltaTime) const
    {
        return FMath::RoundToInt32(PointsPerSecond * DeltaTime);
    }
};

// ============================================================================
// Noise Configuration
// ============================================================================

/** A LiDAR's noise model: Gaussian range jitter and ray drop (general, and by intensity), drawn per
 *  ray from NoiseSeed, and the atmosphere's attenuation of intensity. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FLiDARNoiseConfig
{
    GENERATED_BODY()

    /** Standard deviation of the Gaussian noise on the range measurement (cm). 0 = no noise. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR|Noise",
        meta = (ClampMin = "0.0"))
    float RangeNoiseSigma = 0.0f;

    /** General probability of dropping any point (0-1). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR|Noise",
        meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float DropOffRate = 0.0f;

    /** Intensity threshold below which a point may be dropped: the drop probability rises
     *  linearly from 0 at the threshold to 1 at zero intensity. 0 = off. Works on its own (it
     *  does not need DropOffRate or RangeNoiseSigma). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR|Noise",
        meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float DropOffIntensityLimit = 0.0f;

    /** Atmosphere attenuation rate per meter. Affects intensity: I *= exp(-2 * rate * dist). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR|Noise",
        meta = (ClampMin = "0.0"))
    float AtmosphereAttenuationRate = 0.004f;

    /**
     * Seed of this sensor's noise (range jitter, ray drop). Each ray's noise is a function of
     * this seed, the frame's index in the session (0 at every session start and at
     * InitializeSensor) and the ray's index in the frame — and of nothing else, so it does not
     * depend on any other ray: same seed, same scene, same frames = the same points, and a hit
     * that appears or disappears changes no other point. Written to sensor_config.json as
     * `noise_config.noise_seed`. Only used when the noise model is on (HasNoise).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR|Noise")
    int32 NoiseSeed = 12345;

    /** Whether the per-ray noise model runs (range jitter and ray drop); the atmosphere
     *  attenuation of intensity is applied whatever this says.
     *  @return true when RangeNoiseSigma, DropOffRate or DropOffIntensityLimit is > 0. */
    bool HasNoise() const { return RangeNoiseSigma > 0.0f || DropOffRate > 0.0f || DropOffIntensityLimit > 0.0f; }
};

// ============================================================================
// Semantic Label Configuration
// ============================================================================

/** Whether a LiDAR labels its points (class and instance ids) and the palette it names. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FLiDARLabelConfig
{
    GENERATED_BODY()

    /** Label each point: its class ID is the class its world's labels give the hit mesh (from its
     *  RS_Seg tags, RS ADR-0051; 0 for a mesh no tag labels and for anything that is not a mesh),
     *  and its instance ID the session's id of that component. Off: both are 0. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR|Labels")
    bool bEnableSemanticLabels = true;

    /** Optional palette, the asset type SemanticSegmentationSensor uses. Only its PaletteName is
     *  read: written to sensor_config.json as `label_config.palette`. No class names are resolved. Empty means its
     *  world's (USensorWorldSubsystem::LabelPalette, RS ADR-0051); with labels on, a set asset that is not the world's
     *  refuses the sensor's start. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LiDAR|Labels",
        meta = (EditCondition = "bEnableSemanticLabels"))
    TObjectPtr<class USemanticPaletteAsset> PaletteAsset;
};

// ============================================================================
// Per-Point Data (Internal, not USTRUCT)
// ============================================================================

/**
 * FLiDARPoint
 *
 * Internal representation of a single LiDAR measurement.
 * Stored in sensor-local coordinates (cm). Converted to meters at export.
 */
struct FLiDARPoint
{
    FVector Position;       // sensor-local XYZ in cm
    FVector Normal;         // surface normal at hit point (world space, unit vector)
    float Intensity;        // 0.0 - 1.0 normalized
    float Range;            // distance from sensor in cm
    float IncidenceAngle;   // angle between beam and surface normal in radians [0, PI/2]
    uint8 ClassID;          // semantic class of the hit mesh, from its world's labels (0 = unlabeled)
    uint16 ChannelID;       // ring/channel index
    uint32 InstanceID;      // per-session id of the hit component, dense from 1; 0 = none (ULiDARSensor::SessionInstanceId)
    FColor Color;           // RGBA color (populated by cubemap sampling when enabled)

    FLiDARPoint()
        : Position(FVector::ZeroVector)
        , Normal(FVector::UpVector)
        , Intensity(0.0f)
        , Range(0.0f)
        , IncidenceAngle(0.0f)
        , ClassID(0)
        , ChannelID(0)
        , InstanceID(0)
        , Color(FColor::White)
    {}
};
