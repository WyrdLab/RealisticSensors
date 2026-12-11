#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "LiDARSensors/LiDARTypes.h"
#include "LiDARSensorPreset.generated.h"

/**
 * ULiDARSensorPreset
 *
 * Data asset containing LiDAR hardware specifications for simulation.
 * Use ApplyPreset() on ULiDARSensor to stamp these values into sensor config.
 *
 * Built-in presets are defined as subclasses (e.g., ULiDARSensorPreset_VLP16).
 * Users can create custom presets in the Content Browser:
 *   Right-click -> Miscellaneous -> Data Asset -> LiDARSensorPreset
 *
 * REFERENCES:
 *   - Velodyne VLP-16 / VLP-32C Product Datasheet (Velodyne Lidar, Inc.)
 *   - Ouster OS1 Datasheet rev06 (Ouster, Inc.)
 *   - Hesai Pandar XT-32 Datasheet (Hesai Technology Co.)
 */
UCLASS(BlueprintType)
class REALISTICSENSORS_API ULiDARSensorPreset : public UDataAsset
{
    GENERATED_BODY()

public:

    //~ ========================================================================
    //~ Identity
    //~ ========================================================================

    /** The preset's name: written to sensor_config.json as `preset` once applied (empty: the
     *  asset's name is written instead). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    FString ModelName;

    /** The maker's name, for reference: nothing reads it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    FString Manufacturer;

    /** Datasheet provenance or conversion notes. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (MultiLine = true))
    FString Description;

    // ========================================================================
    // Scan Geometry
    // ========================================================================

    /** Scan mode: Rotating, SolidState, or NonRepetitive. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scan")
    EScanMode ScanMode = EScanMode::Rotating;

    /** Number of vertical laser channels. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scan",
        meta = (ClampMin = "1", ClampMax = "512"))
    int32 Channels = 16;

    /** Upper bound of vertical FOV in degrees (positive = above horizon). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scan",
        meta = (ClampMin = "-90.0", ClampMax = "90.0"))
    float UpperFOV = 15.0f;

    /** Lower bound of vertical FOV in degrees (negative = below horizon). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scan",
        meta = (ClampMin = "-90.0", ClampMax = "90.0"))
    float LowerFOV = -15.0f;

    /** Horizontal field of view in degrees (SolidState and NonRepetitive; Rotating ignores it and
     *  sweeps 360). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scan",
        meta = (ClampMin = "1.0", ClampMax = "360.0"))
    float HorizontalFOV = 360.0f;

    // ========================================================================
    // Timing
    // ========================================================================

    /** Rotation frequency in Hz (Rotating mode). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Timing",
        meta = (ClampMin = "0.1", ClampMax = "50.0",
                EditCondition = "ScanMode == EScanMode::Rotating",
                EditConditionHides))
    float RotationFrequency = 10.0f;

    /** Integration period in seconds: NonRepetitive's sweep, and the longest slice a NonRepetitive
     *  or SolidState frame fires (FLiDARScanConfig::IntegrationPeriod). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Timing",
        meta = (ClampMin = "0.01", ClampMax = "5.0",
                EditCondition = "ScanMode == EScanMode::NonRepetitive",
                EditConditionHides))
    float IntegrationPeriod = 0.1f;

    /** Rays fired per second, across all channels (FLiDARScanConfig::PointsPerSecond). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Timing",
        meta = (ClampMin = "1000"))
    int32 PointsPerSecond = 300000;

    // ========================================================================
    // Range
    // ========================================================================

    /** Maximum detection range in meters. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Range",
        meta = (ClampMin = "1.0"))
    float MaxRangeM = 100.0f;

    /** Minimum detection range in meters. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Range",
        meta = (ClampMin = "0.0"))
    float MinRangeM = 0.5f;

    // ========================================================================
    // Utility
    // ========================================================================

    /** Vertical FOV span in degrees.
     *  @return UpperFOV - LowerFOV, in degrees. */
    UFUNCTION(BlueprintCallable, BlueprintPure)
    float GetVerticalFOV() const { return UpperFOV - LowerFOV; }
};

// ============================================================================
// Built-in Hardware Presets
// ============================================================================

/** Velodyne VLP-16 (Puck) - 16 channel, 100m range */
UCLASS(BlueprintType)
class REALISTICSENSORS_API ULiDARSensorPreset_VLP16 : public ULiDARSensorPreset
{
    GENERATED_BODY()
public:
    ULiDARSensorPreset_VLP16();
};

/** Velodyne VLP-32C (Ultra Puck) - 32 channel, 200m range */
UCLASS(BlueprintType)
class REALISTICSENSORS_API ULiDARSensorPreset_VLP32C : public ULiDARSensorPreset
{
    GENERATED_BODY()
public:
    ULiDARSensorPreset_VLP32C();
};

/** Ouster OS1-64 - 64 channel, 120m range */
UCLASS(BlueprintType)
class REALISTICSENSORS_API ULiDARSensorPreset_OS1_64 : public ULiDARSensorPreset
{
    GENERATED_BODY()
public:
    ULiDARSensorPreset_OS1_64();
};

/** Ouster OS1-128 - 128 channel, 120m range */
UCLASS(BlueprintType)
class REALISTICSENSORS_API ULiDARSensorPreset_OS1_128 : public ULiDARSensorPreset
{
    GENERATED_BODY()
public:
    ULiDARSensorPreset_OS1_128();
};

/** Hesai Pandar XT-32 - 32 channel, 120m range */
UCLASS(BlueprintType)
class REALISTICSENSORS_API ULiDARSensorPreset_XT32 : public ULiDARSensorPreset
{
    GENERATED_BODY()
public:
    ULiDARSensorPreset_XT32();
};
