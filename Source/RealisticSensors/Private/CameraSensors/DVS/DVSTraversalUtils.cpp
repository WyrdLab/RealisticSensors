#include "CameraSensors/DVS/DVSTraversalUtils.h"
#include "Core/LogCategories.h"
#include "Misc/FileHelper.h"

void FDVSTraversalUtils::BuildTraversalIndices(
    TArray<int32>& OutIndices,
    int32 Width,
    int32 Height,
    EDVSTraversalPattern Pattern,
    int32 Seed)
{
    switch (Pattern)
    {
        case EDVSTraversalPattern::ColumnMajor:
            BuildColumnMajor(OutIndices, Width, Height);
            break;
        case EDVSTraversalPattern::RandomShuffle:
            BuildRandomShuffle(OutIndices, Width, Height, Seed);
            break;
        case EDVSTraversalPattern::SpiralOutward:
            BuildSpiralOutward(OutIndices, Width, Height);
            break;
        case EDVSTraversalPattern::SpiralInward:
            BuildSpiralInward(OutIndices, Width, Height);
            break;
        case EDVSTraversalPattern::Custom:
            // Custom requires explicit call to BuildCustomTraversalIndices
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("DVSTraversalUtils: Custom pattern requires BuildCustomTraversalIndices(), using RowMajor"));
            // Fall through
        case EDVSTraversalPattern::RowMajor:
        default:
            BuildRowMajor(OutIndices, Width, Height);
            break;
    }
}

bool FDVSTraversalUtils::BuildCustomTraversalIndices(
    TArray<int32>& OutIndices,
    const FDVSConfig& Config,
    int32 Width,
    int32 Height)
{
    // Try file path first
    if (!Config.CustomTraversalFilePath.FilePath.IsEmpty())
    {
        if (LoadTraversalFromFile(OutIndices, Config.CustomTraversalFilePath.FilePath, Width, Height))
        {
            return true;
        }
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("DVSTraversalUtils: Failed to load from file '%s', trying string"),
            *Config.CustomTraversalFilePath.FilePath);
    }

    // Fall back to string
    if (!Config.CustomTraversalString.IsEmpty())
    {
        if (ParseTraversalString(OutIndices, Config.CustomTraversalString, Width, Height))
        {
            return true;
        }
    }

    UE_LOG(LogRealisticSensors, Error,
        TEXT("DVSTraversalUtils: No valid custom pattern provided"));
    return false;
}

bool FDVSTraversalUtils::ParseTraversalString(
    TArray<int32>& OutIndices,
    const FString& IndicesString,
    int32 Width,
    int32 Height)
{
    if (IndicesString.IsEmpty())
    {
        return false;
    }

    OutIndices.Empty();

    // Parse comma-separated values, ignoring whitespace
    TArray<FString> Tokens;
    IndicesString.ParseIntoArray(Tokens, TEXT(","), true);

    OutIndices.Reserve(Tokens.Num());

    for (const FString& Token : Tokens)
    {
        FString Trimmed = Token.TrimStartAndEnd();
        if (Trimmed.IsEmpty())
        {
            continue;
        }

        if (!Trimmed.IsNumeric())
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("DVSTraversalUtils: Invalid token '%s' in traversal string"), *Trimmed);
            return false;
        }

        int32 Index = FCString::Atoi(*Trimmed);
        OutIndices.Add(Index);
    }

    return ValidateIndices(OutIndices, Width, Height);
}

bool FDVSTraversalUtils::LoadTraversalFromFile(
    TArray<int32>& OutIndices,
    const FString& FilePath,
    int32 Width,
    int32 Height)
{
    FString FileContents;
    if (!FFileHelper::LoadFileToString(FileContents, *FilePath))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("DVSTraversalUtils: Failed to load file '%s'"), *FilePath);
        return false;
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("DVSTraversalUtils: Loaded traversal pattern from '%s'"), *FilePath);

    return ParseTraversalString(OutIndices, FileContents, Width, Height);
}

bool FDVSTraversalUtils::ValidateIndices(const TArray<int32>& Indices, int32 Width, int32 Height)
{
    int32 NumPixels = Width * Height;

    if (Indices.Num() != NumPixels)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("DVSTraversalUtils: Index count %d != expected %d (%dx%d)"),
            Indices.Num(), NumPixels, Width, Height);
        return false;
    }

    // Validate all indices present exactly once
    TSet<int32> Seen;
    Seen.Reserve(NumPixels);

    for (int32 Idx : Indices)
    {
        if (Idx < 0 || Idx >= NumPixels)
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("DVSTraversalUtils: Index %d out of range [0, %d)"), Idx, NumPixels);
            return false;
        }
        if (Seen.Contains(Idx))
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("DVSTraversalUtils: Duplicate index %d in pattern"), Idx);
            return false;
        }
        Seen.Add(Idx);
    }

    return true;
}

void FDVSTraversalUtils::BuildRowMajor(TArray<int32>& OutIndices, int32 Width, int32 Height)
{
    int32 NumPixels = Width * Height;
    OutIndices.SetNumUninitialized(NumPixels);

    for (int32 i = 0; i < NumPixels; i++)
    {
        OutIndices[i] = i;
    }
}

void FDVSTraversalUtils::BuildColumnMajor(TArray<int32>& OutIndices, int32 Width, int32 Height)
{
    int32 NumPixels = Width * Height;
    OutIndices.SetNumUninitialized(NumPixels);

    int32 OutIdx = 0;
    for (int32 X = 0; X < Width; X++)
    {
        for (int32 Y = 0; Y < Height; Y++)
        {
            OutIndices[OutIdx++] = Y * Width + X;
        }
    }
}

void FDVSTraversalUtils::BuildRandomShuffle(TArray<int32>& OutIndices, int32 Width, int32 Height, int32 Seed)
{
    // Start with row-major
    BuildRowMajor(OutIndices, Width, Height);

    // Fisher-Yates shuffle with seeded RNG
    FRandomStream RNG(Seed);
    for (int32 i = OutIndices.Num() - 1; i > 0; i--)
    {
        int32 j = RNG.RandRange(0, i);
        Swap(OutIndices[i], OutIndices[j]);
    }
}

void FDVSTraversalUtils::BuildSpiralOutward(TArray<int32>& OutIndices, int32 Width, int32 Height)
{
    int32 NumPixels = Width * Height;
    OutIndices.SetNumUninitialized(NumPixels);

    // Start from center, spiral outward
    int32 CenterX = Width / 2;
    int32 CenterY = Height / 2;

    // Direction vectors: right, down, left, up
    const int32 DX[] = {1, 0, -1, 0};
    const int32 DY[] = {0, 1, 0, -1};

    int32 X = CenterX;
    int32 Y = CenterY;
    int32 Dir = 0;
    int32 StepsInDir = 1;
    int32 StepsTaken = 0;
    int32 DirectionChanges = 0;

    TArray<bool> Visited;
    Visited.SetNumZeroed(NumPixels);

    int32 OutIdx = 0;

    // Upper bound on iterations to prevent infinite loop
    int32 MaxIterations = NumPixels * 4;
    int32 Iterations = 0;

    while (OutIdx < NumPixels && Iterations < MaxIterations)
    {
        Iterations++;

        // Add current position if valid and not visited
        if (X >= 0 && X < Width && Y >= 0 && Y < Height)
        {
            int32 Idx = Y * Width + X;
            if (!Visited[Idx])
            {
                OutIndices[OutIdx++] = Idx;
                Visited[Idx] = true;
            }
        }

        // Move to next position
        X += DX[Dir];
        Y += DY[Dir];
        StepsTaken++;

        // Check if we need to turn
        if (StepsTaken >= StepsInDir)
        {
            StepsTaken = 0;
            Dir = (Dir + 1) % 4;
            DirectionChanges++;

            // Increase step count every 2 direction changes
            if (DirectionChanges % 2 == 0)
            {
                StepsInDir++;
            }
        }
    }

    // If spiral didn't cover all pixels (edge case), fill remaining with unvisited
    if (OutIdx < NumPixels)
    {
        for (int32 i = 0; i < NumPixels && OutIdx < NumPixels; i++)
        {
            if (!Visited[i])
            {
                OutIndices[OutIdx++] = i;
            }
        }
    }
}

void FDVSTraversalUtils::BuildSpiralInward(TArray<int32>& OutIndices, int32 Width, int32 Height)
{
    // Build outward spiral then reverse
    BuildSpiralOutward(OutIndices, Width, Height);
    Algo::Reverse(OutIndices);
}
