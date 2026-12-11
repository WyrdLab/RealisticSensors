#include "LiDARSensors/LiDARSensorPreset.h"

// ============================================================================
// Built-in Presets
// ============================================================================

ULiDARSensorPreset_VLP16::ULiDARSensorPreset_VLP16()
{
    ModelName = TEXT("VLP-16");
    Manufacturer = TEXT("Velodyne Lidar");
    Description = TEXT(
        "Velodyne VLP-16 (Puck). 16 channels, 30 deg vertical FOV.\n"
        "300K points/sec, 5-20Hz rotation (default 10Hz).\n"
        "Source: Velodyne VLP-16 User Manual 63-9243 Rev. B");
    Channels = 16;
    UpperFOV = 15.0f;
    LowerFOV = -15.0f;
    HorizontalFOV = 360.0f;
    RotationFrequency = 10.0f;
    PointsPerSecond = 300000;
    MaxRangeM = 100.0f;
    MinRangeM = 0.5f;
}

ULiDARSensorPreset_VLP32C::ULiDARSensorPreset_VLP32C()
{
    ModelName = TEXT("VLP-32C");
    Manufacturer = TEXT("Velodyne Lidar");
    Description = TEXT(
        "Velodyne VLP-32C (Ultra Puck). 32 channels, 40 deg vertical FOV.\n"
        "~600K points/sec, 5-20Hz rotation (default 10Hz).\n"
        "Source: Velodyne VLP-32C Datasheet 63-9325 Rev. D");
    Channels = 32;
    UpperFOV = 15.0f;
    LowerFOV = -25.0f;
    HorizontalFOV = 360.0f;
    RotationFrequency = 10.0f;
    PointsPerSecond = 600000;
    MaxRangeM = 200.0f;
    MinRangeM = 0.5f;
}

ULiDARSensorPreset_OS1_64::ULiDARSensorPreset_OS1_64()
{
    ModelName = TEXT("OS1-64");
    Manufacturer = TEXT("Ouster");
    Description = TEXT(
        "Ouster OS1-64. 64 channels, 45 deg vertical FOV.\n"
        "1.31M points/sec at 1024x10 mode.\n"
        "Source: Ouster OS1 Datasheet rev06");
    Channels = 64;
    UpperFOV = 22.5f;
    LowerFOV = -22.5f;
    HorizontalFOV = 360.0f;
    RotationFrequency = 10.0f;
    PointsPerSecond = 1310720;
    MaxRangeM = 120.0f;
    MinRangeM = 0.3f;
}

ULiDARSensorPreset_OS1_128::ULiDARSensorPreset_OS1_128()
{
    ModelName = TEXT("OS1-128");
    Manufacturer = TEXT("Ouster");
    Description = TEXT(
        "Ouster OS1-128. 128 channels, 45 deg vertical FOV.\n"
        "2.62M points/sec at 2048x10 mode.\n"
        "Source: Ouster OS1 Datasheet rev06");
    Channels = 128;
    UpperFOV = 22.5f;
    LowerFOV = -22.5f;
    HorizontalFOV = 360.0f;
    RotationFrequency = 10.0f;
    PointsPerSecond = 2621440;
    MaxRangeM = 120.0f;
    MinRangeM = 0.3f;
}

ULiDARSensorPreset_XT32::ULiDARSensorPreset_XT32()
{
    ModelName = TEXT("Pandar XT-32");
    Manufacturer = TEXT("Hesai Technology");
    Description = TEXT(
        "Hesai Pandar XT-32. 32 channels, 31 deg vertical FOV.\n"
        "~640K points/sec at 10Hz.\n"
        "Source: Hesai Pandar XT-32 Datasheet V1.5");
    Channels = 32;
    UpperFOV = 15.0f;
    LowerFOV = -16.0f;
    HorizontalFOV = 360.0f;
    RotationFrequency = 10.0f;
    PointsPerSecond = 640000;
    MaxRangeM = 120.0f;
    MinRangeM = 0.5f;
}
