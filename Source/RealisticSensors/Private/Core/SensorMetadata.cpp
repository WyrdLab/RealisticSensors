// ==========================================================================
// RealisticSensors Plugin - FSensorMetadataBuilder Implementation
// ==========================================================================
//
// Implements the metadata builder for per-frame JSON export.
// See SensorMetadata.h for class documentation and usage examples.
//
// COORDINATE SYSTEM NOTES:
//   The SetPose methods export Unreal Engine coordinates directly:
//   - Left-handed, Z-up coordinate system
//   - Position in Unreal units (centimeters by default)
//   - Rotation as Pitch/Yaw/Roll in degrees
//   - Transform matrix is 4x4 row-major
//
//   Dataset consumers may need to convert to their target convention:
//   - ROS: right-handed, Z-up, X-forward
//   - OpenCV: right-handed, Y-down, Z-forward
//
// JSON STRUCTURE:
//   {
//     "frame": <int64>,
//     "capture_start_ns": <int64>,   (ADR-0034; exact integers)
//     "capture_end_ns": <int64>,
//     "sensor_name": "<string>",
//     "sensor_type": "<ESensorType value name, bare: RGBCamera>",
//     "extrinsics": {
//       "position": [x, y, z],
//       "rotation_pyr": [pitch, yaw, roll],
//       "forward_vector": [x, y, z],
//       "transform_matrix_4x4": [16 floats, row-major]
//     },
//     <custom_fields...>,
//     "output_files": ["path1", "path2", ...]
//   }
//
// ==========================================================================
#include "Core/SensorMetadata.h"
#include "Core/RsJson.h"   // RS::Json::Serialize — every RS JSON writer goes through it
#include "Dom/JsonObject.h"
#include "Core/LogCategories.h"

// ============================================================================
// FSensorMetadataBuilder - Construction/Destruction
// ============================================================================

FSensorMetadataBuilder::FSensorMetadataBuilder()
{
    // Initialize root JSON object - this will contain all metadata fields
    RootObject = MakeShared<FJsonObject>();
    
    // Pre-create extrinsics object for pose data
    // This is populated by SetPose() and added to root when SetPose is called
    ExtrinsicsObject = MakeShared<FJsonObject>();
}

FSensorMetadataBuilder::~FSensorMetadataBuilder() = default;

// ============================================================================
// FSensorMetadataBuilder - Core Identification
// ============================================================================

void FSensorMetadataBuilder::SetCaptureTime(int64 FrameNumber, int64 CaptureStartNs, int64 CaptureEndNs)
{
    // Exact integer text, not SetNumberField(double): a double rounds past 2^53 ns (~104 days
    // of world time). Test: RealisticSensors.CaptureTime.ExactIntegersPast2e53.
    RootObject->SetField(TEXT("frame"), ExactInteger(FrameNumber));
    RootObject->SetField(TEXT("capture_start_ns"), ExactInteger(CaptureStartNs));
    RootObject->SetField(TEXT("capture_end_ns"), ExactInteger(CaptureEndNs));
}

TSharedRef<FJsonValue> FSensorMetadataBuilder::ExactInteger(int64 Value)
{
    return MakeShared<FJsonValueNumberString>(FString::Printf(TEXT("%lld"), Value));
}

void FSensorMetadataBuilder::SetSensor(const FString& Name, ESensorType Type)
{
    RootObject->SetStringField(TEXT("sensor_name"), Name);

    // The bare value name ("RGBCamera"), never UEnum::GetValueAsString's "ESensorType::RGBCamera"
    // (testbed 2.1d D6). Test: RealisticSensors.Export.ConfigSensorTypeIsTheBareName.
    RootObject->SetStringField(TEXT("sensor_type"),
        StaticEnum<ESensorType>()->GetNameStringByValue(static_cast<int64>(Type)));
}

// ============================================================================
// FSensorMetadataBuilder - Pose (Extrinsics)
// ============================================================================

void FSensorMetadataBuilder::SetPose(const FVector& Position, const FRotator& Rotation)
{
    // Compute forward vector from rotation
    // FRotator::Vector() returns the unit vector pointing in the direction of the rotation
    SetPose(Position, Rotation, Rotation.Vector());
}

void FSensorMetadataBuilder::SetPose(const FVector& Position, const FRotator& Rotation, const FVector& Forward)
{
    // =========================================================================
    // Position Array [X, Y, Z]
    // Units: Unreal units (centimeters by default)
    // =========================================================================
    TArray<TSharedPtr<FJsonValue>> PosArray;
    PosArray.Add(MakeShared<FJsonValueNumber>(Position.X));
    PosArray.Add(MakeShared<FJsonValueNumber>(Position.Y));
    PosArray.Add(MakeShared<FJsonValueNumber>(Position.Z));
    ExtrinsicsObject->SetArrayField(TEXT("position"), PosArray);
    
    // =========================================================================
    // Rotation Array [Pitch, Yaw, Roll]
    // Units: Degrees
    // Convention: Unreal's FRotator (Pitch=Y-axis, Yaw=Z-axis, Roll=X-axis)
    // =========================================================================
    TArray<TSharedPtr<FJsonValue>> RotArray;
    RotArray.Add(MakeShared<FJsonValueNumber>(Rotation.Pitch));
    RotArray.Add(MakeShared<FJsonValueNumber>(Rotation.Yaw));
    RotArray.Add(MakeShared<FJsonValueNumber>(Rotation.Roll));
    ExtrinsicsObject->SetArrayField(TEXT("rotation_pyr"), RotArray);
    
    // =========================================================================
    // Forward Vector [X, Y, Z]
    // Normalized unit vector pointing in sensor's forward direction
    // =========================================================================
    TArray<TSharedPtr<FJsonValue>> FwdArray;
    FwdArray.Add(MakeShared<FJsonValueNumber>(Forward.X));
    FwdArray.Add(MakeShared<FJsonValueNumber>(Forward.Y));
    FwdArray.Add(MakeShared<FJsonValueNumber>(Forward.Z));
    ExtrinsicsObject->SetArrayField(TEXT("forward_vector"), FwdArray);
    
    // =========================================================================
    // 4x4 Transform Matrix (row-major)
    // Format: [m00, m01, m02, m03, m10, m11, m12, m13, m20, m21, m22, m23, m30, m31, m32, m33]
    // 
    // This provides the complete rigid body transform including any scale.
    // For most sensors, scale is 1.0 (identity).
    // 
    // Matrix layout (row-major):
    //   | R00 R01 R02 Tx |
    //   | R10 R11 R12 Ty |
    //   | R20 R21 R22 Tz |
    //   |  0   0   0   1 |
    // 
    // Where R is the 3x3 rotation matrix and T is the translation vector.
    // =========================================================================
    FTransform Transform(Rotation, Position);
    FMatrix Matrix = Transform.ToMatrixWithScale();
    
    TArray<TSharedPtr<FJsonValue>> TransformArray;
    TransformArray.Reserve(16);
    
    for (int32 Row = 0; Row < 4; Row++)
    {
        for (int32 Col = 0; Col < 4; Col++)
        {
            TransformArray.Add(MakeShared<FJsonValueNumber>(Matrix.M[Row][Col]));
        }
    }
    ExtrinsicsObject->SetArrayField(TEXT("transform_matrix_4x4"), TransformArray);
    
    // Add extrinsics object to root
    RootObject->SetObjectField(TEXT("extrinsics"), ExtrinsicsObject);
}

void FSensorMetadataBuilder::SetPose(const FTransform& WorldTransform)
{
    // Extract components from transform
    // GetLocation() returns position in world space
    // GetRotation() returns quaternion, .Rotator() converts to Euler angles
    // GetForwardVector() returns the X-axis of the transform (forward direction)
    FVector Position = WorldTransform.GetLocation();
    FRotator Rotation = WorldTransform.GetRotation().Rotator();
    FVector Forward = WorldTransform.GetRotation().GetForwardVector();
    
    SetPose(Position, Rotation, Forward);
}

// ============================================================================
// FSensorMetadataBuilder - Output Files
// ============================================================================

void FSensorMetadataBuilder::AddOutputFile(const FString& FilePath)
{
    // Accumulate paths - they're added to JSON in ToJSON()
    OutputFiles.Add(FilePath);
}

// ============================================================================
// FSensorMetadataBuilder - Custom Fields
// ============================================================================

void FSensorMetadataBuilder::AddCustomField(const FString& Key, const FString& Value)
{
    RootObject->SetStringField(Key, Value);
}

void FSensorMetadataBuilder::AddCustomField(const FString& Key, double Value)
{
    RootObject->SetNumberField(Key, Value);
}

void FSensorMetadataBuilder::AddCustomField(const FString& Key, int64 Value)
{
    // JSON stores all numbers as double-precision floats
    // Integers up to 2^53 can be represented exactly
    RootObject->SetNumberField(Key, static_cast<double>(Value));
}

void FSensorMetadataBuilder::AddCustomField(const FString& Key, bool Value)
{
    RootObject->SetBoolField(Key, Value);
}

void FSensorMetadataBuilder::AddCustomArray(const FString& Key, const TArray<float>& Values)
{
    TArray<TSharedPtr<FJsonValue>> JsonArray;
    JsonArray.Reserve(Values.Num());
    
    for (float Val : Values)
    {
        JsonArray.Add(MakeShared<FJsonValueNumber>(Val));
    }
    
    RootObject->SetArrayField(Key, JsonArray);
}

void FSensorMetadataBuilder::AddCustomArray(const FString& Key, const TArray<FString>& Values)
{
    TArray<TSharedPtr<FJsonValue>> JsonArray;
    JsonArray.Reserve(Values.Num());
    
    for (const FString& Val : Values)
    {
        JsonArray.Add(MakeShared<FJsonValueString>(Val));
    }
    
    RootObject->SetArrayField(Key, JsonArray);
}

void FSensorMetadataBuilder::AddCustomObject(const FString& Key, TSharedPtr<FJsonObject> Object)
{
    RootObject->SetObjectField(Key, Object);
}

void FSensorMetadataBuilder::AddCustomNull(const FString& Key)
{
    RootObject->SetField(Key, MakeShared<FJsonValueNull>());
}

void FSensorWarmup::AddChannel(const FString& Channel, int32 Count)
{
    if (Count <= 0)
    {
        return;
    }
    int32& Declared = Channels.FindOrAdd(Channel);
    Declared = FMath::Max(Declared, Count);
    Frames = FMath::Max(Frames, Count);
}

void FSensorMetadataBuilder::SetWarmup(const FSensorWarmup& Warmup)
{
    RootObject->SetField(TEXT("warmup_frames"), ExactInteger(Warmup.Frames));
    TSharedPtr<FJsonObject> ChannelsObj = MakeShared<FJsonObject>();
    for (const TPair<FString, int32>& Pair : Warmup.Channels)
    {
        ChannelsObj->SetField(Pair.Key, ExactInteger(Pair.Value));
    }
    RootObject->SetObjectField(TEXT("warmup_channels"), ChannelsObj);
}

// ============================================================================
// FSensorMetadataBuilder - Output Generation
// ============================================================================

FString FSensorMetadataBuilder::ToJSON(bool bPrettyPrint) const
{
    // =========================================================================
    // Add output files array to root
    // This is done at serialization time so files can be added incrementally
    // =========================================================================
    TArray<TSharedPtr<FJsonValue>> FilesArray;
    FilesArray.Reserve(OutputFiles.Num());
    
    for (const FString& File : OutputFiles)
    {
        FilesArray.Add(MakeShared<FJsonValueString>(File));
    }
    RootObject->SetArrayField(TEXT("output_files"), FilesArray);

    // =========================================================================
    // Serialize to string
    // Pretty print uses 4-space indentation for human readability
    // Condensed format minimizes file size for production datasets
    // =========================================================================
    // Through RS::Json::Serialize, which writes a non-finite number as null (Python rejects `nan`).
    return RS::Json::Serialize(RootObject.ToSharedRef(),
                               bPrettyPrint ? RS::Json::EStyle::Pretty : RS::Json::EStyle::Condensed);
}
