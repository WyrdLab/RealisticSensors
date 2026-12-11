#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/DVS/DVSTypes.h"

/**
 * FDVSTraversalUtils
 * 
 * Utility functions for generating pixel traversal patterns.
 * Used by both CPU and GPU DVS generators for consistent ordering.
 */
class REALISTICSENSORS_API FDVSTraversalUtils
{
public:
    /**
     * Build pixel traversal indices for the given pattern.
     * 
     * @param OutIndices    Output array of linear pixel indices (size = Width * Height)
     * @param Width         Image width
     * @param Height        Image height
     * @param Pattern       Traversal pattern type
     * @param Seed          Random seed (only used for RandomShuffle)
     */
    static void BuildTraversalIndices(
        TArray<int32>& OutIndices,
        int32 Width,
        int32 Height,
        EDVSTraversalPattern Pattern,
        int32 Seed = 12345);

    /**
     * Build traversal indices from FDVSConfig custom pattern settings.
     * Tries file path first, then falls back to string.
     * 
     * @param OutIndices    Output array
     * @param Config        DVS config containing CustomTraversalFilePath and CustomTraversalString
     * @param Width         Image width (for validation)
     * @param Height        Image height (for validation)
     * @return              True if custom indices are valid
     */
    static bool BuildCustomTraversalIndices(
        TArray<int32>& OutIndices,
        const FDVSConfig& Config,
        int32 Width,
        int32 Height);

    /**
     * Parse traversal indices from a comma-separated string.
     * Whitespace and newlines are ignored.
     * 
     * @param OutIndices    Output array
     * @param IndicesString Comma-separated indices (e.g., "0,5,3,1,4,2")
     * @param Width         Image width (for validation)
     * @param Height        Image height (for validation)
     * @return              True if parsing succeeded and indices are valid
     */
    static bool ParseTraversalString(
        TArray<int32>& OutIndices,
        const FString& IndicesString,
        int32 Width,
        int32 Height);

    /**
     * Load traversal indices from a file.
     * File should contain comma-separated integers.
     * 
     * @param OutIndices    Output array
     * @param FilePath      Path to file
     * @param Width         Image width (for validation)
     * @param Height        Image height (for validation)
     * @return              True if file loaded and indices are valid
     */
    static bool LoadTraversalFromFile(
        TArray<int32>& OutIndices,
        const FString& FilePath,
        int32 Width,
        int32 Height);

private:
    static void BuildRowMajor(TArray<int32>& OutIndices, int32 Width, int32 Height);
    static void BuildColumnMajor(TArray<int32>& OutIndices, int32 Width, int32 Height);
    static void BuildRandomShuffle(TArray<int32>& OutIndices, int32 Width, int32 Height, int32 Seed);
    static void BuildSpiralOutward(TArray<int32>& OutIndices, int32 Width, int32 Height);
    static void BuildSpiralInward(TArray<int32>& OutIndices, int32 Width, int32 Height);

    /** Validate that indices array contains each index exactly once */
    static bool ValidateIndices(const TArray<int32>& Indices, int32 Width, int32 Height);
};
