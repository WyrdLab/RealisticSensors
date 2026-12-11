// ==========================================================================
// RealisticSensors Plugin - Sensor Metadata Builder
// ==========================================================================
//
// PURPOSE:
//   Provides a flexible builder pattern for constructing per-frame metadata
//   JSON that accompanies exported sensor data. Enables consistent metadata
//   format across all sensor types while allowing sensor-specific extensions.
//
// CONTENTS:
//   - FSensorMetadataBuilder: Fluent builder for JSON metadata construction
//
// USAGE:
//   FSensorMetadataBuilder Builder;
//   Builder.SetCaptureTime(123, CaptureStartNs, CaptureEndNs);
//   Builder.SetSensor("FrontCamera", ESensorType::RGBCamera);
//   Builder.SetPose(GetComponentTransform());
//   Builder.AddCustomField("exposure_ms", 16.67f);
//   Builder.AddOutputFile("rgb/000123.png");
//   FString JSON = Builder.ToJSON();
//
// OUTPUT FORMAT:
//   The builder produces JSON compatible with common ML dataset formats.
//   Example output:
//   {
//     "frame": 123,
//     "capture_start_ns": 4100000000,
//     "capture_end_ns": 4100000000,
//     "sensor_name": "FrontCamera",
//     "sensor_type": "RGBCamera",
//     "extrinsics": {
//       "position": [100.0, 200.0, 150.0],
//       "rotation_pyr": [0.0, 45.0, 0.0],
//       "forward_vector": [0.707, 0.707, 0.0],
//       "transform_matrix_4x4": [...]
//     },
//     "exposure_ms": 16.67,
//     "output_files": ["rgb/000123.png"]
//   }
//
// COORDINATE SYSTEM NOTES:
//   The extrinsics are exported in Unreal Engine coordinates:
//   - Left-handed, Z-up
//   - Position in centimeters (Unreal units)
//   - Rotation as Pitch/Yaw/Roll in degrees (Unreal convention)
//   - Transform matrix is row-major 4x4
//
//   For OpenCV/ROS coordinate conventions, post-processing is required:
//   - ROS: right-handed, Z-up, X-forward
//   - OpenCV: right-handed, Y-down, Z-forward
//
// THREAD SAFETY:
//   FSensorMetadataBuilder is NOT thread-safe. Create one instance per
//   frame per sensor. The typical pattern is:
//   - Create builder on game thread
//   - Populate with sensor data
//   - Call ToJSON() and pass string to async export
//   - Let builder go out of scope
//
// DEPENDENCIES:
//   - CoreMinimal.h (Unreal types)
//   - SensorCoreTypes.h (ESensorType enum)
//   - Json module (FJsonObject, serialization)
//
// RELATED FILES:
//   - SensorMetadata.cpp: Implementation
//   - SensorExportUtils.h: Uses metadata builder for export
//   - SensorBase.h: Base class creates metadata in ExportFrame()
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "Core/SensorCoreTypes.h"

// Forward declaration - implementation uses full Json headers
class FJsonObject;
class FJsonValue;

/**
 * A sensor's start-of-session warm-up (RS ADR-0034 "Coverage"). Every frame 0..N is
 * WRITTEN; these are the leading frames that may be unsettled (Frames) or lack a channel
 * (Channels: channel name -> how many leading frames lack it). Written to sensor_config.json
 * as `warmup_frames` / `warmup_channels`, always both — 0 / {} when there is none.
 */
struct REALISTICSENSORS_API FSensorWarmup
{
    int32 Frames = 0;
    TMap<FString, int32> Channels;

    /** The first Count frames of a session lack Channel. Widens Frames to cover them.
     *  @param Channel  The channel; a Channels key, so one differing only in case is the same.
     *  @param Count    How many leading frames lack it; 0 or less does nothing. A channel added
     *                  twice keeps the larger count. */
    void AddChannel(const FString& Channel, int32 Count);
};

/**
 * FSensorMetadataBuilder
 * 
 * Flexible builder for constructing per-frame sensor metadata JSON.
 * 
 * Designed for the ML dataset generation use case where each sensor frame
 * needs accompanying metadata describing timing, pose, intrinsics, and
 * any sensor-specific parameters.
 * 
 * DESIGN PHILOSOPHY:
 *   - Base sensors add common fields (frame, capture time, pose)
 *   - Subclasses extend with sensor-specific fields (intrinsics, exposure, etc.)
 *   - Custom fields allow ad-hoc extension without modifying the builder
 * 
 * BUILDER PATTERN:
 *   Methods can be chained for fluent construction, but most return void
 *   to keep the implementation simple. Order of method calls doesn't matter
 *   except that ToJSON() must be called last.
 * 
 * MEMORY MANAGEMENT:
 *   Uses TSharedPtr internally for JSON objects. Safe to copy but typically
 *   used as stack-allocated temporary.
 * 
 * THREAD SAFETY:
 *   NOT thread-safe. Use one instance per thread/frame.
 * 
 * EXAMPLE - Basic usage:
 *   FSensorMetadataBuilder Builder;
 *   Builder.SetCaptureTime(TimingInfo.FrameNumber, TimingInfo.CaptureStartNs, TimingInfo.CaptureEndNs);
 *   Builder.SetSensor(SensorName, SensorType);
 *   Builder.SetPose(TimingInfo.CaptureTransform);
 *   FString JSON = Builder.ToJSON();
 * 
 * EXAMPLE - With camera intrinsics:
 *   FSensorMetadataBuilder Builder;
 *   // ... core fields ...
 *   
 *   // Add intrinsics as nested object
 *   TSharedPtr<FJsonObject> IntrinsicsObj = MakeShared<FJsonObject>();
 *   IntrinsicsObj->SetNumberField("fx", Intrinsics.Fx);
 *   IntrinsicsObj->SetNumberField("fy", Intrinsics.Fy);
 *   IntrinsicsObj->SetNumberField("cx", Intrinsics.Cx);
 *   IntrinsicsObj->SetNumberField("cy", Intrinsics.Cy);
 *   Builder.AddCustomObject("intrinsics", IntrinsicsObj);
 * 
 * EXAMPLE - DVS sensor with event count:
 *   Builder.AddCustomField("event_count", static_cast<int64>(Events.Num()));
 *   Builder.AddCustomField("on_event_count", static_cast<int64>(OnCount));
 *   Builder.AddCustomField("off_event_count", static_cast<int64>(OffCount));
 */
class REALISTICSENSORS_API FSensorMetadataBuilder
{
public:
    /**
     * Default constructor.
     * Initializes internal JSON objects.
     */
    FSensorMetadataBuilder();
    
    /**
     * Destructor.
     * Releases JSON object references.
     */
    ~FSensorMetadataBuilder();

    // =========================================================================
    // Core Identification Fields
    // =========================================================================
    
    /**
     * Set the frame number and the capture time (ADR-0034) — the frame's only time fields.
     *
     * @param FrameNumber     Sequential frame index (0-based)
     * @param CaptureStartNs  FSensorTimingInfo::CaptureStartNs (world time, ns)
     * @param CaptureEndNs    FSensorTimingInfo::CaptureEndNs (world time, ns); == start
     *                        for an instant capture
     *
     * JSON output (all three EXACT integers — a double would round past 2^53 ns, ~104 days):
     *   "frame": 123,
     *   "capture_start_ns": 1234567890123,
     *   "capture_end_ns": 1234567890123
     */
    void SetCaptureTime(int64 FrameNumber, int64 CaptureStartNs, int64 CaptureEndNs);

    /**
     * A JSON number whose text is the exact decimal integer (FJsonValueNumberString). Every
     * int64 that must survive past 2^53 goes through this; SetNumberField(double) rounds.
     * Readers see a plain JSON integer.
     *
     * @param Value  The integer.
     * @return A number value whose text is Value in decimal ("%lld").
     */
    static TSharedRef<FJsonValue> ExactInteger(int64 Value);
    
    /**
     * Set sensor identification.
     * 
     * @param Name  Sensor instance name (e.g., "FrontCamera", "LeftLiDAR")
     * @param Type  Sensor type enum value
     * 
     * JSON output:
     *   "sensor_name": "FrontCamera",
     *   "sensor_type": "RGBCamera"   (the bare ESensorType value name)
     */
    void SetSensor(const FString& Name, ESensorType Type);

    // =========================================================================
    // Pose (Extrinsics)
    // =========================================================================
    
    /**
     * Set world pose from position and rotation.
     * 
     * Forward vector is computed from rotation.
     * 
     * @param Position  World position in Unreal units (centimeters)
     * @param Rotation  World rotation (Pitch, Yaw, Roll in degrees)
     * 
     * COORDINATE SYSTEM:
     *   Values are in Unreal Engine coordinates (left-handed, Z-up, cm units).
     *   Dataset consumers may need to convert to their target convention.
     */
    void SetPose(const FVector& Position, const FRotator& Rotation);
    
    /**
     * Set world pose with explicit forward vector.
     * 
     * Use when forward vector is known or differs from rotation-derived forward.
     * 
     * @param Position  World position in Unreal units (centimeters)
     * @param Rotation  World rotation (Pitch, Yaw, Roll in degrees)
     * @param Forward   Explicit forward direction vector (will be normalized)
     * 
     * JSON output (in "extrinsics" object):
     *   "position": [X, Y, Z],
     *   "rotation_pyr": [Pitch, Yaw, Roll],
     *   "forward_vector": [X, Y, Z],
     *   "transform_matrix_4x4": [16 floats, row-major]
     */
    void SetPose(const FVector& Position, const FRotator& Rotation, const FVector& Forward);
    
    /**
     * Set world pose from FTransform.
     * 
     * Convenience overload that extracts position, rotation, and forward vector
     * from a transform. Most commonly used with FSensorTimingInfo::CaptureTransform.
     * 
     * @param WorldTransform  Full world transform of the sensor
     * 
     * NOTE: This should use the capture-time transform, not current transform,
     *       to ensure correct alignment with async-captured image data.
     */
    void SetPose(const FTransform& WorldTransform);

    // =========================================================================
    // Output Files
    // =========================================================================
    
    /**
     * Add a single output file path.
     * 
     * @param FilePath  Relative path from dataset root (e.g., "rgb/000123.png")
     * 
     * Paths are accumulated and output as array in ToJSON().
     */
    void AddOutputFile(const FString& FilePath);

    // =========================================================================
    // Custom Fields (Sensor-Specific Extension)
    // =========================================================================
    
    /**
     * Add a custom string field.
     * 
     * @param Key    Field name (should be valid JSON key, lowercase_snake_case recommended)
     * @param Value  String value
     */
    void AddCustomField(const FString& Key, const FString& Value);
    
    /**
     * Add a custom floating-point number field.
     * 
     * @param Key    Field name
     * @param Value  Double-precision value (JSON uses double internally)
     */
    void AddCustomField(const FString& Key, double Value);
    
    /**
     * Add a custom integer field.
     * 
     * @param Key    Field name
     * @param Value  64-bit integer (stored as double in JSON, ~15 digits of precision)
     * 
     * NOTE: For values > 2^53, precision may be lost in JSON. Consider storing
     *       as string for very large integers.
     */
    void AddCustomField(const FString& Key, int64 Value);
    
    /**
     * Add a custom boolean field.
     * 
     * @param Key    Field name
     * @param Value  Boolean value
     */
    void AddCustomField(const FString& Key, bool Value);
    
    /**
     * Add a custom array of floating-point numbers.
     * 
     * @param Key     Field name
     * @param Values  Array of float values
     * 
     * Useful for: camera matrix, distortion coefficients, quaternions, etc.
     */
    void AddCustomArray(const FString& Key, const TArray<float>& Values);
    
    /**
     * Add a custom array of strings.
     * 
     * @param Key     Field name
     * @param Values  Array of string values
     * 
     * Useful for: class labels, tag lists, etc.
     */
    void AddCustomArray(const FString& Key, const TArray<FString>& Values);
    
    /**
     * Add a nested JSON object for complex data.
     * 
     * @param Key     Field name
     * @param Object  Pre-built JSON object
     * 
     * Useful for: camera intrinsics, sensor-specific config blocks, etc.
     * 
     * EXAMPLE:
     *   TSharedPtr<FJsonObject> Intrinsics = MakeShared<FJsonObject>();
     *   Intrinsics->SetNumberField("fx", 500.0);
     *   Intrinsics->SetNumberField("fy", 500.0);
     *   Builder.AddCustomObject("intrinsics", Intrinsics);
     */
    void AddCustomObject(const FString& Key, TSharedPtr<FJsonObject> Object);

    /**
     * Write Key as JSON null: the field exists and does not apply to this sensor (a writer
     * never omits a field; e.g. an orthographic camera's "intrinsics").
     *
     * @param Key  The field's key; it replaces a field already set under the same key, compared
     *             ignoring case (on UE 5.8 FJsonObject keys are UE::FSharedString, whose == and hash
     *             ignore case).
     */
    void AddCustomNull(const FString& Key);

    /**
     * Declare the sensor's session warm-up (sensor_config.json only).
     *
     * JSON output (both keys always):
     *   "warmup_frames": 2,
     *   "warmup_channels": { "instance": 2 }
     *
     * @param Warmup  The warm-up: Frames, and one key per channel of Channels.
     */
    void SetWarmup(const FSensorWarmup& Warmup);

    // =========================================================================
    // Output Generation
    // =========================================================================
    
    /**
     * Convert the builder contents to a JSON string.
     * 
     * @param bPrettyPrint  If true, format with indentation and newlines.
     *                      If false, compact single-line output.
     * @return Complete JSON string
     * 
     * This finalizes the JSON by adding the output_files array.
     * The builder can be reused after calling ToJSON(), but typically
     * a new builder is created per frame.
     */
    FString ToJSON(bool bPrettyPrint = true) const;
    
    /**
     * Get the underlying JSON object for direct manipulation.
     * 
     * @return Shared pointer to the root JSON object
     * 
     * Use sparingly - prefer the typed Add* methods when possible.
     * Useful for advanced scenarios like merging metadata objects.
     */
    TSharedPtr<FJsonObject> GetJsonObject() const { return RootObject; }

private:
    /** Root JSON object containing all metadata fields */
    TSharedPtr<FJsonObject> RootObject;
    
    /** Nested object for extrinsics (pose) data */
    TSharedPtr<FJsonObject> ExtrinsicsObject;
    
    /** Accumulated output file paths (added to JSON in ToJSON()) */
    TArray<FString> OutputFiles;
};
