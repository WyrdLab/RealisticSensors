#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "CameraMathLibrary.generated.h"

/**
 * Static camera optics utility functions exposed to Blueprint.
 */
UCLASS()
class REALISTICSENSORS_API UCameraMathLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:

	/** Physical sensor dimension in mm from pixel pitch and resolution.
	 *  @param PixelPitchUm      Pixel pitch in micrometres.
	 *  @param ResolutionPixels  Pixel count along the dimension.
	 *  @return PixelPitchUm * ResolutionPixels / 1000, in millimetres. */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "RealisticSensors|CameraMath")
	static float ComputeSensorSizeMm(float PixelPitchUm, int32 ResolutionPixels);

	/** Horizontal FOV in degrees from focal length and physical sensor width. Returns 0 if FocalLengthMm <= 0.
	 *  @param FocalLengthMm  Lens focal length in millimetres.
	 *  @param SensorSizeMm   Sensor width in millimetres.
	 *  @return 2 * atan(SensorSizeMm / (2 * FocalLengthMm)) in degrees; 0 when FocalLengthMm <= 0. */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "RealisticSensors|CameraMath")
	static float ComputeFOVDegrees(float FocalLengthMm, float SensorSizeMm);
};
