// ==========================================================================
// RealisticSensors Plugin - Convenience Header for Core Sensor Types
// ==========================================================================
//
// PURPOSE:
//   Single include for the most commonly needed sensor types.
//   Reduces boilerplate includes in sensor implementations.
//
// CONTENTS (via includes):
//   - ESensorType, ESensorCaptureState (from SensorCoreTypes.h)
//   - FSensorTimingInfo, FSensorCaptureStats (from SensorTimingTypes.h)
//
// FOR OTHER TYPES, INCLUDE DIRECTLY:
//   - Output configurations: #include "Core/SensorOutputTypes.h"
//   - Metadata building:     #include "Core/SensorMetadata.h"
//   - Camera intrinsics:     #include "CameraSensors/CameraSensorTypes.h"
//
// ==========================================================================
#pragma once

#include "Core/SensorCoreTypes.h"
#include "Core/SensorTimingTypes.h"
