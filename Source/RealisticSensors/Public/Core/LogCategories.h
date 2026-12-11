#pragma once

#include "CoreMinimal.h"
#include "Stats/Stats.h"

// Log Category
REALISTICSENSORS_API DECLARE_LOG_CATEGORY_EXTERN(LogRealisticSensors, Log, All);

// Stats Group
DECLARE_STATS_GROUP(TEXT("RealisticSensors"), STATGROUP_RealisticSensors, STATCAT_Advanced);

DECLARE_CYCLE_STAT_EXTERN(TEXT("Sensor Capture Total"), STAT_SensorCapture, STATGROUP_RealisticSensors, REALISTICSENSORS_API);
DECLARE_CYCLE_STAT_EXTERN(TEXT("Scene Capture"), STAT_SceneCapture, STATGROUP_RealisticSensors, REALISTICSENSORS_API);
DECLARE_CYCLE_STAT_EXTERN(TEXT("GPU Readback"), STAT_GPUReadback, STATGROUP_RealisticSensors, REALISTICSENSORS_API);
DECLARE_CYCLE_STAT_EXTERN(TEXT("Pixel Processing"), STAT_PixelProcessing, STATGROUP_RealisticSensors, REALISTICSENSORS_API);
DECLARE_CYCLE_STAT_EXTERN(TEXT("Export Encode"), STAT_ExportEncode, STATGROUP_RealisticSensors, REALISTICSENSORS_API);
DECLARE_CYCLE_STAT_EXTERN(TEXT("Export Write"), STAT_ExportWrite, STATGROUP_RealisticSensors, REALISTICSENSORS_API);

DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Pending Readbacks"), STAT_PendingReadbacks, STATGROUP_RealisticSensors, REALISTICSENSORS_API);
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Pending Exports"), STAT_PendingExports, STATGROUP_RealisticSensors, REALISTICSENSORS_API);
