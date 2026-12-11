#include "Utilities/CameraMathLibrary.h"

float UCameraMathLibrary::ComputeSensorSizeMm(float PixelPitchUm, int32 ResolutionPixels)
{
	return PixelPitchUm * ResolutionPixels / 1000.0f;
}

float UCameraMathLibrary::ComputeFOVDegrees(float FocalLengthMm, float SensorSizeMm)
{
	if (FocalLengthMm <= 0.0f)
	{
		return 0.0f;
	}

	float FOVRad = 2.0f * FMath::Atan(SensorSizeMm / (2.0f * FocalLengthMm));
	return FMath::RadiansToDegrees(FOVRad);
}
