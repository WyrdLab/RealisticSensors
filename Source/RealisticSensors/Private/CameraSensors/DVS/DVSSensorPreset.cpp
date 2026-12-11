#include "CameraSensors/DVS/DVSSensorPreset.h"
#include "Utilities/CameraMathLibrary.h"

// ============================================================================
// Utility
// ============================================================================

float UDVSSensorPreset::GetSensorWidthMm() const
{
	return UCameraMathLibrary::ComputeSensorSizeMm(PixelPitchUm, ResolutionX);
}

float UDVSSensorPreset::GetSensorHeightMm() const
{
	return UCameraMathLibrary::ComputeSensorSizeMm(PixelPitchUm, ResolutionY);
}

float UDVSSensorPreset::ComputeFOVDegrees() const
{
	return UCameraMathLibrary::ComputeFOVDegrees(DefaultFocalLengthMm, GetSensorWidthMm());
}

#if WITH_EDITOR
void UDVSSensorPreset::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	ComputedFOVDegrees = ComputeFOVDegrees();
}
#endif

// ============================================================================
// Built-in Presets
// ============================================================================

UDVSSensorPreset_DAVIS346::UDVSSensorPreset_DAVIS346()
{
	ModelName = TEXT("DAVIS346");
	Manufacturer = TEXT("iniVation / SynSense");
	Description = TEXT(
		"Spec: 14.3% ON / 22.5% OFF contrast sensitivity at 50% pixel response.\n"
		"Thresholds: ln(1.143)=0.134, ln(1.225)=0.203.\n"
		"Sigma: ~0.03, estimated from v2e simulator defaults (Hu et al., CVPRW 2021).\n"
		"Only one percentile reported; no direct sigma derivation from datasheet.\n"
		"Source: iniVation Product Specifications 2025-06: https://inivation.com/wp-content/uploads/2025/06/Product-Specifications-1.pdf");
	ResolutionX = 346;
	ResolutionY = 260;
	PixelPitchUm = 18.5f;
	DefaultFocalLengthMm = 4.5f;
	ComputedFOVDegrees = ComputeFOVDegrees();
	PositiveThreshold = 0.134f;
	NegativeThreshold = 0.203f;
	SigmaPositive = 0.03f;
	SigmaNegative = 0.03f;
}

UDVSSensorPreset_DVXplorer::UDVSSensorPreset_DVXplorer()
{
	ModelName = TEXT("DVXplorer");
	Manufacturer = TEXT("iniVation / SynSense");
	Description = TEXT(
		"Spec: 13% at 50% pixel response, 27.5% at 99.9% pixel response.\n"
		"These are the SAME threshold at two confidence levels, not ON/OFF asymmetry.\n"
		"Threshold: ln(1.13)=0.122 (median pixel).\n"
		"Sigma: (ln(1.275)-ln(1.13))/3.09 = 0.039 (derived from percentile spread).\n"
		"Dynamic range: 90 dB at 99.9% response, 110 dB at 50% response.\n"
		"Source: iniVation Product Specifications 2025-06");
	ResolutionX = 640;
	ResolutionY = 480;
	PixelPitchUm = 9.0f;
	DefaultFocalLengthMm = 4.5f;
	ComputedFOVDegrees = ComputeFOVDegrees();
	PositiveThreshold = 0.122f;
	NegativeThreshold = 0.122f;
	SigmaPositive = 0.039f;
	SigmaNegative = 0.039f;
}

UDVSSensorPreset_DVXplorerLite::UDVSSensorPreset_DVXplorerLite()
{
	ModelName = TEXT("DVXplorer Lite");
	Manufacturer = TEXT("iniVation / SynSense");
	Description = TEXT(
		"Same pixel design as DVXplorer, lower resolution.\n"
		"Threshold and sigma values identical to DVXplorer.\n"
		"Source: iniVation Product Specifications 2025-06: https://inivation.com/wp-content/uploads/2025/06/Product-Specifications-1.pdf");
	ResolutionX = 320;
	ResolutionY = 240;
	PixelPitchUm = 18.0f;
	DefaultFocalLengthMm = 4.5f;
	ComputedFOVDegrees = ComputeFOVDegrees();
	PositiveThreshold = 0.122f;
	NegativeThreshold = 0.122f;
	SigmaPositive = 0.039f;
	SigmaNegative = 0.039f;
}

UDVSSensorPreset_DVXplorerMicro::UDVSSensorPreset_DVXplorerMicro()
{
	ModelName = TEXT("DVXplorer Micro");
	Manufacturer = TEXT("iniVation / SynSense");
	Description = TEXT(
		"Same pixel design as DVXplorer. S-mount (M12) lens.\n"
		"Focal length not set (M12 lenses vary widely).\n"
		"Source: iniVation Product Specifications 2025-06: https://inivation.com/wp-content/uploads/2025/06/Product-Specifications-1.pdf");
	ResolutionX = 640;
	ResolutionY = 480;
	PixelPitchUm = 9.0f;
	DefaultFocalLengthMm = 0.0f;
	ComputedFOVDegrees = ComputeFOVDegrees();
	PositiveThreshold = 0.122f;
	NegativeThreshold = 0.122f;
	SigmaPositive = 0.039f;
	SigmaNegative = 0.039f;
}
