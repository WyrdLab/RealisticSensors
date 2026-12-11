#include "Core/SensorOutputTypes.h"
#include "Core/SensorExportUtils.h"

// ============================================================================
// FImageOutputConfig Implementation
// ============================================================================

FString FImageOutputConfig::GetExtension() const
{
    return FSensorExportUtils::GetImageExtension(Format);
}

// ============================================================================
// SensorOutputHelpers
// ============================================================================

namespace SensorOutputHelpers
{
    // ========================================================================
    // GetOutputSubfolders Overloads for Unified Configs
    // ========================================================================

    TArray<FString> GetOutputSubfolders(
        const TArray<FDepthSensorOutputConfig>& Configs,
        const FString& MetadataSubfolder)
    {
        TSet<FString> UniqueSubfolders;

        for (const FDepthSensorOutputConfig& Config : Configs)
        {
            if (Config.IsValid())
            {
                UniqueSubfolders.Add(Config.Subfolder);
            }
        }

        if (!MetadataSubfolder.IsEmpty())
        {
            UniqueSubfolders.Add(MetadataSubfolder);
        }

        return UniqueSubfolders.Array();
    }

    TArray<FString> GetOutputSubfolders(
        const TArray<FSemanticOutputConfig>& Configs,
        const FString& MetadataSubfolder)
    {
        TSet<FString> UniqueSubfolders;

        for (const FSemanticOutputConfig& Config : Configs)
        {
            if (Config.IsValid())
            {
                UniqueSubfolders.Add(Config.Subfolder);
            }
        }

        if (!MetadataSubfolder.IsEmpty())
        {
            UniqueSubfolders.Add(MetadataSubfolder);
        }

        return UniqueSubfolders.Array();
    }

    TArray<FString> GetOutputSubfolders(
        const TArray<FDVSOutputConfig>& Configs,
        const FString& MetadataSubfolder)
    {
        TSet<FString> UniqueSubfolders;

        for (const FDVSOutputConfig& Config : Configs)
        {
            if (Config.IsValid())
            {
                UniqueSubfolders.Add(Config.Subfolder);
            }
        }

        if (!MetadataSubfolder.IsEmpty())
        {
            UniqueSubfolders.Add(MetadataSubfolder);
        }

        return UniqueSubfolders.Array();
    }

    TArray<FString> GetOutputSubfolders(
        const TArray<FOpticalFlowOutputConfig>& Configs,
        const FString& MetadataSubfolder)
    {
        TSet<FString> UniqueSubfolders;

        for (const FOpticalFlowOutputConfig& Config : Configs)
        {
            if (Config.IsValid())
            {
                UniqueSubfolders.Add(Config.Subfolder);
            }
        }

        if (!MetadataSubfolder.IsEmpty())
        {
            UniqueSubfolders.Add(MetadataSubfolder);
        }

        return UniqueSubfolders.Array();
    }

    TArray<FString> GetOutputSubfolders(
        const TArray<FLiDAROutputConfig>& Configs,
        const FString& MetadataSubfolder)
    {
        TSet<FString> UniqueSubfolders;

        for (const FLiDAROutputConfig& Config : Configs)
        {
            if (Config.IsValid())
            {
                UniqueSubfolders.Add(Config.Subfolder);
            }
        }

        if (!MetadataSubfolder.IsEmpty())
        {
            UniqueSubfolders.Add(MetadataSubfolder);
        }

        return UniqueSubfolders.Array();
    }

    TArray<FString> GetOutputSubfolders(
        const TArray<FThermalOutputConfig>& Configs,
        const FString& MetadataSubfolder)
    {
        TSet<FString> UniqueSubfolders;

        for (const FThermalOutputConfig& Config : Configs)
        {
            if (Config.IsValid())
            {
                UniqueSubfolders.Add(Config.Subfolder);
            }
        }

        if (!MetadataSubfolder.IsEmpty())
        {
            UniqueSubfolders.Add(MetadataSubfolder);
        }

        return UniqueSubfolders.Array();
    }
}