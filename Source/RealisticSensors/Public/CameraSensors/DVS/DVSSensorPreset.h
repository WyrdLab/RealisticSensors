#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "DVSSensorPreset.generated.h"

/**
 * UDVSSensorPreset
 *
 * Data asset containing DVS hardware specifications for simulation.
 * Use ApplyPreset() on UDVSSensor to stamp these values into sensor config.
 *
 * Built-in presets are defined as subclasses (e.g., UDVSSensorPreset_DAVIS346).
 * Users can create custom presets in the Content Browser:
 *   Right-click -> Miscellaneous -> Data Asset -> DVSSensorPreset
 *
 * CONVERTING DATASHEET VALUES TO SIMULATION PARAMETERS:
 *
 *   Contrast Thresholds
 *   -------------------
 *   DVS contrast thresholds operate in log-intensity space. Datasheets typically
 *   report contrast sensitivity as a percentage (e.g., 14.3%). To convert:
 *
 *     Threshold = ln(1 + SensitivityPercent / 100)
 *
 *   Some sensors report asymmetric ON/OFF thresholds (e.g., DAVIS346: 14.3% ON,
 *   22.5% OFF). Others report a single symmetric value (e.g., DVXplorer: 13%).
 * 
 *   Examples:
 *     14.3% -> ln(1.143) = 0.134
 *     22.5% -> ln(1.225) = 0.203
 *     13.0% -> ln(1.130) = 0.122
 *
 *
 *   Threshold Mismatch (Sigma)
 *   --------------------------
 *   Real DVS pixels have manufacturing variation causing per-pixel threshold
 *   offsets, modeled as Gaussian: Threshold_pixel ~ N(Threshold_mean, Sigma).
 *
 *   Datasheets may report sensitivity at multiple pixel-response percentiles:
 *     - 50% pixel response = median threshold (use as PositiveThreshold/NegativeThreshold)
 *     - 99.9% pixel response = worst-case threshold
 *
 *   To derive sigma from two percentile measurements:
 *     Sigma = (ln(1 + Worst/100) - ln(1 + Median/100)) / InvNormCDF(Percentile)
 *
 *   For 99.9th percentile, InvNormCDF(0.999) = 3.09:
 *     DVXplorer: (ln(1.275) - ln(1.13)) / 3.09 = (0.243 - 0.122) / 3.09 = 0.039
 *
 *   When only one percentile is available, sigma must be estimated from literature.
 *   The v2e simulator (Hu et al., CVPRW 2021) uses configurable sigma values that
 *   provide a reasonable reference for DAVIS-generation sensors.
 *
 * REFERENCES:
 *   - Lichtsteiner et al., "A 128x128 120 dB 15 us Latency Asynchronous Temporal
 *     Contrast Vision Sensor," IEEE JSSC 43(2), pp. 566-576, 2008.
 *   - Hu et al., "v2e: From Video Frames to Realistic DVS Events,"
 *     IEEE/CVF CVPRW, pp. 1312-1321, 2021.
 *   - Graca & Delbruck, "Shining Light on the DVS Pixel: A Tutorial and Discussion
 *     About Biasing and Optimization," IEEE/CVF CVPRW, 2023.
 *   - Joubert et al., "Event Camera Simulator Improvements via Characterized
 *     Parameters," Frontiers in Neuroscience 15, 2021.
 */
UCLASS(BlueprintType)
class REALISTICSENSORS_API UDVSSensorPreset : public UDataAsset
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

	/** Datasheet provenance, citation, or conversion notes. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (MultiLine = true))
	FString Description;

	//~ ========================================================================
	//~ Sensor Resolution
	//~ ========================================================================

	/** The sensor's width in pixels, stamped as the DVS sensor's ImageWidth (session-fixed: refused
	 *  while a session records the sensor). With PixelPitchUm it gives the physical width. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Resolution",
		meta = (ClampMin = "1", ClampMax = "8192"))
	int32 ResolutionX = 346;

	/** The sensor's height in pixels, stamped as ImageHeight (as ResolutionX). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Resolution",
		meta = (ClampMin = "1", ClampMax = "8192"))
	int32 ResolutionY = 260;

	/** Pixel pitch in micrometers. Used for physical sensor size calculation. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Resolution",
		meta = (ClampMin = "0.1", ClampMax = "100.0"))
	float PixelPitchUm = 18.5f;

	// ========================================================================
	// Optics (Lens-dependent)
	// ========================================================================

	/** Default focal length in mm. 0 = don't change FOV on apply. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Optics")
	float DefaultFocalLengthMm = 0.0f;

	/** Computed horizontal FOV from focal length and physical sensor size. Read-only. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Optics")
	float ComputedFOVDegrees = 0.0f;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

	// ========================================================================
	// Contrast Thresholds (log domain)
	// ========================================================================

	/**
	 * Positive (ON) contrast threshold in log-intensity space.
	 * See class documentation for conversion from datasheet percentages.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thresholds",
		meta = (ClampMin = "0.01", ClampMax = "1.0"))
	float PositiveThreshold = 0.3f;

	/** Negative (OFF) contrast threshold in log-intensity space. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thresholds",
		meta = (ClampMin = "0.01", ClampMax = "1.0"))
	float NegativeThreshold = 0.3f;

	/**
	 * Per-pixel threshold mismatch sigma (positive).
	 * Models manufacturing variation. 0 = all pixels identical.
	 * See class documentation for derivation from multi-percentile specs.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thresholds",
		meta = (ClampMin = "0.0", ClampMax = "0.5"))
	float SigmaPositive = 0.0f;

	/** Per-pixel threshold mismatch sigma (negative). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thresholds",
		meta = (ClampMin = "0.0", ClampMax = "0.5"))
	float SigmaNegative = 0.0f;


	// ========================================================================
	// Utility
	// ========================================================================

	/** Physical sensor width in mm: PixelPitchUm * ResolutionX / 1000
	 *  @return The width in millimetres. */
	UFUNCTION(BlueprintCallable, BlueprintPure)
	float GetSensorWidthMm() const;

	/** Physical sensor height in mm: PixelPitchUm * ResolutionY / 1000
	 *  @return The height in millimetres. */
	UFUNCTION(BlueprintCallable, BlueprintPure)
	float GetSensorHeightMm() const;

	/**
	 * Horizontal FOV from focal length and physical sensor width.
	 * Returns 0 if DefaultFocalLengthMm is 0.
	 * @return The horizontal FOV in degrees; 0 when DefaultFocalLengthMm is 0 or less.
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure)
	float ComputeFOVDegrees() const;
};

// ============================================================================
// Built-in Hardware Presets
// ============================================================================

/** DAVIS 346 - iniVation / SynSense (CS-mount, 0.18um 1P6M MIM CIS) */
UCLASS(BlueprintType)
class REALISTICSENSORS_API UDVSSensorPreset_DAVIS346 : public UDVSSensorPreset
{
	GENERATED_BODY()
public:
	UDVSSensorPreset_DAVIS346();
};

/** DVXplorer - iniVation / SynSense (CS-mount, 90nm BSI CIS) */
UCLASS(BlueprintType)
class REALISTICSENSORS_API UDVSSensorPreset_DVXplorer : public UDVSSensorPreset
{
	GENERATED_BODY()
public:
	UDVSSensorPreset_DVXplorer();
};

/** DVXplorer Lite - iniVation / SynSense (CS-mount, 90nm BSI CIS, lower resolution) */
UCLASS(BlueprintType)
class REALISTICSENSORS_API UDVSSensorPreset_DVXplorerLite : public UDVSSensorPreset
{
	GENERATED_BODY()
public:
	UDVSSensorPreset_DVXplorerLite();
};

/** DVXplorer Micro - iniVation / SynSense (S-mount/M12, 90nm BSI CIS, 16g) */
UCLASS(BlueprintType)
class REALISTICSENSORS_API UDVSSensorPreset_DVXplorerMicro : public UDVSSensorPreset
{
	GENERATED_BODY()
public:
	UDVSSensorPreset_DVXplorerMicro();
};
