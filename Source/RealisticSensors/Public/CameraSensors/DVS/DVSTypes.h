#pragma once

#include "CoreMinimal.h"
#include "DVSTypes.generated.h"

// ============================================================================
// Processing Mode
// ============================================================================

/**
 * Processing backend for DVS event generation.
 */
UENUM(BlueprintType)
enum class EDVSProcessingMode : uint8
{
    /** CPU-based processing. Most compatible, good for debugging. */
    CPU         UMETA(DisplayName = "CPU"),
    
    /** GPU compute shader with async readback. Best performance, 1-2 frame latency. */
    GPU         UMETA(DisplayName = "GPU"),
    
    /** Auto-select based on hardware (prefers GPU). */
    Auto        UMETA(DisplayName = "Auto")
};

/**
 * Controls GPU readback behavior for deterministic capture scenarios.
 */
UENUM(BlueprintType)
enum class EDVSReadbackMode : uint8
{
    /** Non-blocking async readback: the GPU generator's events, the CPU generator's input frame and the source RGB
     *  are read back without the game thread waiting for the GPU, a few frames later. Default. A synchronous
     *  capture still reads its own frame back blocking. */
    Async       UMETA(DisplayName = "Async (Recommended)"),
    
    /** Blocking readback: each frame read back inside its capture. Zero latency but causes frame stalls. The
     *  events are the same in either mode. */
    Blocking    UMETA(DisplayName = "Blocking (Deterministic)")
};

// Why two modes (measured on UE 5.7, 2026-07-14, a 12-shot headless focus sweep): a scene-colour capture
// forces the PostProcessing show flag off (SceneCaptureRendering.cpp), so depth of field never reaches
// SCS_SceneColorHDR (byte-identical across the sweep), while SCS_FinalColorHDR shows a strong, fully
// deterministic focus response. Log-differencing is invariant to a constant exposure scale
// (log(k·L2) − log(k·L1) = log(L2/L1)), so with exposure locked the thresholds carry over and only the
// LogEpsilon regime moves: the exposure bias is the one calibration knob. Focus is driven through the
// engine's own PostProcessSettings, not a mirror knob; render_api keyframes a dotted path
// (`<DVS component>.PostProcessSettings.DepthOfFieldFocalDistance`, the testbed's
// stages/render_api_configs/render_config_DVSFocusSweep.json),
// and a nested track needs an explicit time-0 key (the automatic one cannot read a dotted path).
/**
 * What the DVS differencer sees. In Optical mode, InitializeSensor overrides a hand-set CaptureSource
 * (logged when it was neither SCS_SceneColorHDR nor SCS_FinalColorHDR), sets DepthOfFieldFstop 1.4 and
 * turns on the DepthOfFieldFocalDistance override, leaving the focal distance at its current value
 * (default 0). DoF stays off until a focus distance is set: the engine draws depth of field only with the
 * DepthOfField show flag on, r.DepthOfFieldQuality > 0 and a focal distance > 0. An Optical capture records `input_mode`,
 * `optical_exposure_bias_ev` and, with a preset, `dof_sensor_width_mm` in its sensor config, and each frame
 * an `optics` block (`focus_distance` in cm, `fstop`) read at capture time; a Radiance capture records
 * `input_mode` only.
 */
UENUM(BlueprintType)
enum class EDVSInputMode : uint8
{
    /** SCS_SceneColorHDR: linear pre-tonemap radiance, no exposure ever. Optically a pinhole. Default. */
    Radiance    UMETA(DisplayName = "Radiance (pinhole, default)"),

    /** SCS_FinalColorHDR + locked manual exposure: post-process optics (depth of field) reach the differencer. */
    Optical     UMETA(DisplayName = "Optical (final color, locked exposure)")
};

/**
 * Timestamp interpolation mode for distributing event times within a frame interval.
 * 
 * When multiple events occur at a pixel between frames, this controls how their
 * timestamps are distributed across the frame interval.
 */
UENUM(BlueprintType)
enum class EDVSTimestampMode : uint8
{
    /** 
     * Uniform distribution across frame interval. 
     * Events at t=0, 1/(N-1), 2/(N-1), ..., 1 of the interval.
     * Simple but events touch frame boundaries.
     */
    Uniform     UMETA(DisplayName = "Uniform"),
    
    /** 
     * Rate-based placement (ESIM-style), at the (N+1)-quantiles of the interval:
     * 1/(N+1), 2/(N+1), ..., N/(N+1).
     *
     * This is an equal-spacing APPROXIMATION, not an exact crossing-time solve, and
     * the docs must not claim otherwise. Under a linear ramp the true k-th crossing
     * is at (k*C/|dL|)*span; with N = floor(|dL|/C), |dL|/C lies in [N, N+1), so
     * (k+1)/(N+1) always fires slightly EARLY (|dL| = 1.4C -> N = 1, true 0.71,
     * emitted 0.50). Better than Uniform, and it never touches the frame boundaries,
     * which is the property that matters downstream. Placing events at the true
     * crossings would need |dL| carried into CalculateEventTimestamp in both
     * generators; nobody has needed that accuracy yet.
     */
    RateBased   UMETA(DisplayName = "Rate-Based"),
    
    /** 
     * Stochastic Inverse Gaussian sampling (DVS-Voltmeter-style).
     * Models event timing as first-passage time from Brownian motion.
     * More realistic temporal spread but non-deterministic.
     */
    Stochastic  UMETA(DisplayName = "Stochastic")
};

/**
 * Controls how the random seed is applied for stochastic timestamp generation.
 * Only affects behavior when TimestampMode is Stochastic.
 */
UENUM(BlueprintType)
enum class EDVSTimestampSeeding : uint8
{
    /** 
     * One stream for the whole SESSION, seeded from TimestampSeed when the generator starts and
     * again at every session start (its Reset). Events coupled across frames: changing the event
     * count in frame N affects timestamps in all subsequent frames of the session.
     */
    Global      UMETA(DisplayName = "Global"),
    
    /** 
     * Reset seed per frame (Seed + FrameNumber). Frames are independent.
     * Same frame always produces same timestamps. Recommended for reproducibility.
     */
    PerFrame    UMETA(DisplayName = "Per-Frame (Recommended)"),
    
    /** 
     * No seeding. True randomness from system RNG.
     * Not reproducible. Use for ML augmentation or when randomness is desired.
     */
    Random      UMETA(DisplayName = "Random")
};

// ============================================================================
// Traversal Pattern
// ============================================================================

/**
 * Pixel traversal pattern for DVS event generation.
 * Controls the order in which pixels are processed, affecting event order
 * in output batches and which pixels are truncated when MaxEventsPerFrame is reached.
 */
UENUM(BlueprintType)
enum class EDVSTraversalPattern : uint8
{
    /** Row-major order (top-left to bottom-right). Default. */
    RowMajor        UMETA(DisplayName = "Row Major"),
    
    /** Column-major order (top-left down, then next column). */
    ColumnMajor     UMETA(DisplayName = "Column Major"),
    
    /** Deterministic random shuffle using PatternSeed. */
    RandomShuffle   UMETA(DisplayName = "Random Shuffle"),
    
    /** Spiral outward from center. */
    SpiralOutward   UMETA(DisplayName = "Spiral Outward"),
    
    /** Spiral inward to center. */
    SpiralInward    UMETA(DisplayName = "Spiral Inward"),
    
    /** Custom pattern from CustomTraversalIndices array. */
    Custom          UMETA(DisplayName = "Custom")
};

// ============================================================================
// Polarity Constants
// ============================================================================

/**
 * DVS event polarity constants.
 * Using 0/1 integer values for compatibility with CARLA, ROS, and academic datasets.
 */
namespace DVSPolarity
{
    constexpr uint8 Negative = 0;  // Brightness decreased (OFF event)
    constexpr uint8 Positive = 1;  // Brightness increased (ON event)
}

// ============================================================================
// Event Structure
// ============================================================================

/**
 * Single DVS event generated when pixel brightness change exceeds threshold.
 * 
 * Memory layout: 16 bytes (cache-friendly, GPU-compatible)
 */
USTRUCT()
struct REALISTICSENSORS_API FDVSEvent
{
    GENERATED_BODY()

    /** Pixel X coordinate (0 to Width-1) */
    UPROPERTY()
    uint16 X = 0;

    /** Pixel Y coordinate (0 to Height-1) */
    UPROPERTY()
    uint16 Y = 0;

    /** Timestamp in nanoseconds (world time based - see FSensorTimingInfo) */
    UPROPERTY()
    int64 TimestampNs = 0;

    /** Polarity: 1 = ON (brighter), 0 = OFF (darker) */
    UPROPERTY()
    uint8 Polarity = DVSPolarity::Positive;

    FDVSEvent() = default;

    FDVSEvent(uint16 InX, uint16 InY, int64 InTimestampNs, uint8 InPolarity)
        : X(InX), Y(InY), TimestampNs(InTimestampNs), Polarity(InPolarity)
    {
    }

    /** Whether this is an ON event.
     *  @return true when Polarity is DVSPolarity::Positive (1). */
    bool IsPositive() const { return Polarity == DVSPolarity::Positive; }
    /** Whether this is an OFF event.
     *  @return true when Polarity is DVSPolarity::Negative (0); a Polarity other than 0 or 1 is
     *          neither positive nor negative. */
    bool IsNegative() const { return Polarity == DVSPolarity::Negative; }

    /** The timestamp in seconds.
     *  @return TimestampNs / 1e9, as a double. */
    double GetTimestampSeconds() const { return TimestampNs / 1e9; }
    /** The timestamp in milliseconds.
     *  @return TimestampNs / 1e6, as a double. */
    double GetTimestampMs() const { return TimestampNs / 1e6; }

    /** A short text form for logs.
     *  @return "(X,Y,t=<TimestampNs>ns,p=<Polarity>)". */
    FString ToString() const
    {
        return FString::Printf(TEXT("(%d,%d,t=%lldns,p=%d)"), X, Y, TimestampNs, Polarity);
    }
};

// ============================================================================
// Event Batch
// ============================================================================

/**
 * FDVSEventBatch
 * 
 * Container for DVS events from a single frame capture.
 * 
 * TIMING MODEL (for ML dataset alignment):
 * 
 * All timing fields reflect the moment of CAPTURE, not delivery/polling.
 * This is critical for multi-sensor synchronization in async GPU pipelines
 * where events may be polled 1-2 frames after the original capture.
 * 
 * - CaptureStartNs/CaptureEndNs: the event window, world time in ns (ADR-0034 decision A):
 *   the previous render -> this render; every event's timestamp lies inside it
 * - CaptureTransform: Sensor world transform at capture time
 * 
 * Compatible with CARLA's timing model where all sensor data carries the
 * timestamp and transform from when it was "generated", not "delivered".
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FDVSEventBatch
{
    GENERATED_BODY()

    /** Events in this batch */
    UPROPERTY()
    TArray<FDVSEvent> Events;

    /** Frame number this batch corresponds to */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 FrameNumber = -1;

    /**
     * Event window start (world time, ns): the PREVIOUS render this batch's brightness
     * change is measured from. == CaptureEndNs for the first frame after the generator
     * starts (no previous render: an empty window, and no events). Written as the frame's
     * capture_start_ns and the DVS2 header's start.
     */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 CaptureStartNs = 0;

    /**
     * Event window end (world time, ns): THIS render — the capture instant, NOT when events
     * were polled. Written as the frame's capture_end_ns and the DVS2 header's end.
     */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 CaptureEndNs = 0;

    /**
     * Sensor world transform at capture time.
     * Critical for moving sensors - reflects position when data was captured,
     * not when events were polled/processed.
     */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    FTransform CaptureTransform;

    /** Source image width */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 ImageWidth = 0;

    /** Source image height */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 ImageHeight = 0;

    /** The number of events.
     *  @return Events.Num(). */
    int32 Num() const { return Events.Num(); }
    /** Whether the batch holds no events (an empty batch can still be a valid frame).
     *  @return true when Events is empty. */
    bool IsEmpty() const { return Events.IsEmpty(); }
    /** Whether the batch belongs to a frame.
     *  @return true when FrameNumber >= 0; false for a default or Reset batch (-1). */
    bool IsValid() const { return FrameNumber >= 0; }

    /** Clear the events (keeping their allocation), the frame number (to -1), the window and the
     *  transform; ImageWidth and ImageHeight are left as they are. */
    void Reset()
    {
        Events.Reset();
        FrameNumber = -1;
        CaptureStartNs = 0;
        CaptureEndNs = 0;
        CaptureTransform = FTransform::Identity;
    }

    /** Reserve room for events, so later Adds do not reallocate.
     *  @param Count  Events to make room for in total (TArray::Reserve). */
    void Reserve(int32 Count) { Events.Reserve(Count); }

    /** Append one event; nothing is checked or sorted.
     *  @param X            Pixel column.
     *  @param Y            Pixel row.
     *  @param TimestampNs  Event time, world time ns.
     *  @param Polarity     DVSPolarity::Positive (1) or ::Negative (0). */
    void Add(uint16 X, uint16 Y, int64 TimestampNs, uint8 Polarity)
    {
        Events.Emplace(X, Y, TimestampNs, Polarity);
    }

    /** The event window's length.
     *  @return CaptureEndNs - CaptureStartNs, ns: 0 for a first frame, <= 0 for an empty window
     *          (negative when the end is before the start). */
    int64 GetDurationNs() const { return CaptureEndNs - CaptureStartNs; }

    /** Count the ON events.
     *  @return The events whose IsPositive is true. */
    int32 CountPositive() const
    {
        int32 Count = 0;
        for (const auto& E : Events) { if (E.IsPositive()) Count++; }
        return Count;
    }

    /** Count the events that are not ON.
     *  @return Num() - CountPositive(): every event whose Polarity is not 1 (the OFF events, and
     *          any other value). */
    int32 CountNegative() const { return Num() - CountPositive(); }

    /** The share of ON events.
     *  @return CountPositive() / Num(), in [0, 1]; 0.5 when the batch is empty. */
    float GetPositiveRatio() const
    {
        return Num() > 0 ? static_cast<float>(CountPositive()) / Num() : 0.5f;
    }
};

// ============================================================================
// Configuration
// ============================================================================

/**
 * DVS sensor configuration based on ESIM model from ETH Zurich.
 * Controls threshold sensitivity, noise, and processing behavior.
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FDVSConfig
{
    GENERATED_BODY()

    // --- Contrast Thresholds ---

    /** Positive threshold (C+). Log-intensity increase to trigger ON event. Typical range: 0.1-0.5 */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (ClampMin = "0.01", ClampMax = "1.0", UIMin = "0.1", UIMax = "0.5"))
    float PositiveThreshold = 0.3f;

    /** Negative threshold (C-). Log-intensity decrease to trigger OFF event. Typical range: 0.1-0.5 */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (ClampMin = "0.01", ClampMax = "1.0", UIMin = "0.1", UIMax = "0.5"))
    float NegativeThreshold = 0.3f;

    /** Noise sigma for positive threshold. 0 = deterministic. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (ClampMin = "0.0", ClampMax = "0.5"))
    float SigmaPositive = 0.0f;

    /** Noise sigma for negative threshold. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (ClampMin = "0.0", ClampMax = "0.5"))
    float SigmaNegative = 0.0f;

    /**
    * Seed for per-pixel threshold mismatch generation.
    * Controls the fixed offset each pixel has from base threshold.
    * Same seed = same per-pixel threshold pattern across runs.
    * Only used when SigmaPositive or SigmaNegative > 0.
    */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (EditCondition = "SigmaPositive > 0 || SigmaNegative > 0"))
    int32 ThresholdMismatchSeed = 12345;

    /** Refractory period in nanoseconds. Minimum time between events at same pixel. Typical: 0-10ms */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (ClampMin = "0", ClampMax = "100000000"))
    int64 RefractoryPeriodNs = 1000000;  // 1ms default

    // --- Processing ---

    /** Use log intensity (recommended). L = log(epsilon + I) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    bool bUseLogIntensity = true;

    /** Epsilon for log calculation. Prevents log(0), models dark current. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (ClampMin = "0.0001", ClampMax = "0.1", EditCondition = "bUseLogIntensity"))
    float LogEpsilon = 0.001f;

    /** Processing backend (CPU, GPU, or Auto). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    EDVSProcessingMode ProcessingMode = EDVSProcessingMode::Auto;

    /** Readback mode. Use Blocking only for deterministic/offline recording. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    EDVSReadbackMode ReadbackMode = EDVSReadbackMode::Async;

    /**
     * Input mode. Radiance (default) = SCS_SceneColorHDR: pre-post-process radiance,
     * behavior identical to before this option existed. Optical = SCS_FinalColorHDR
     * with locked manual exposure: depth of field reaches the differencer — drive
     * PostProcessSettings.DepthOfFieldFocalDistance (cm) to sweep focus.
     * Applied at InitializeSensor; changes afterwards log once and are ignored until re-init.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    EDVSInputMode InputMode = EDVSInputMode::Radiance;

    /**
     * Manual exposure bias (EV stops) for Optical mode. Log-differencing is invariant
     * to this constant scale except through LogEpsilon, so set it to land scene
     * luminance in a sane range — start negative for sunlit scenes (EV0 clips them).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (UIMin = "-15.0", UIMax = "15.0", EditCondition = "InputMode == EDVSInputMode::Optical"))
    float OpticalExposureBiasEV = 0.0f;

    /** Max events per frame. -1 = unlimited. Prevents memory overflow in high-activity scenes.*/
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (ClampMin = "-1", ClampMax = "10000000"))
    int32 MaxEventsPerFrame = 1000000;

    // --- Timestamp Interpolation ---

    /** 
     * How to distribute event timestamps within a frame interval.
     * Uniform: Simple equal spacing (matches CARLA/AirSim).
     * RateBased: ESIM-style threshold crossing times (more physically realistic). Default.
     * Stochastic: DVS-Voltmeter-style random sampling.
     * All three modes are implemented in BOTH backends (FDVSEventGenerator_CPU and
     * _GPU each own a CalculateEventTimestamp) - timestamp assembly is host-side in
     * both cases, the shader only returns per-pixel counts and polarity.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    EDVSTimestampMode TimestampMode = EDVSTimestampMode::RateBased;

    /** 
     * Noise sigma for stochastic timestamp jitter. Controls temporal spread of events.
     * 0 = deterministic (identical to RateBased). Higher values = more randomness.
     * Only used when TimestampMode is Stochastic.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (ClampMin = "0.0", ClampMax = "1.0", UIMin = "0.0", UIMax = "0.5",
                EditCondition = "TimestampMode == EDVSTimestampMode::Stochastic"))
    float SigmaTimestamp = 0.2f;

    /**
     * Seed for stochastic timestamp jitter.
     * Controls randomness in event timing distribution.
     * Same seed = reproducible timestamp sequences across runs.
     * Only used when TimestampMode is Stochastic and TimestampSeeding is not Random.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (EditCondition = "TimestampMode == EDVSTimestampMode::Stochastic && TimestampSeeding != EDVSTimestampSeeding::Random"))
    int32 TimestampSeed = 54321;

    /**
     * Controls how the timestamp seed is applied.
     * PerFrame (default): Reset seed each frame for independent, reproducible frames.
     * Global: One sequence for the session (frames coupled; restarted at every session start).
     * Random: True randomness, not reproducible.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (EditCondition = "TimestampMode == EDVSTimestampMode::Stochastic"))
    EDVSTimestampSeeding TimestampSeeding = EDVSTimestampSeeding::PerFrame;

    // --- Traversal Pattern ---

    /** Pixel traversal pattern. Affects event order and truncation behavior. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    EDVSTraversalPattern TraversalPattern = EDVSTraversalPattern::RowMajor;

    /** Seed for RandomShuffle pattern. Same seed = same pattern across runs. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (EditCondition = "TraversalPattern == EDVSTraversalPattern::RandomShuffle"))
    int32 PatternSeed = 12345;

    /**
     * Custom traversal indices as comma-separated string.
     * Example: "0,5,3,1,4,2" for a 6-pixel image.
     * Must contain each pixel index exactly once (0 to Width*Height-1).
     * Whitespace and newlines are ignored.
     * Only used when TraversalPattern == Custom and CustomTraversalFilePath is empty.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (EditCondition = "TraversalPattern == EDVSTraversalPattern::Custom", MultiLine = true))
    FString CustomTraversalString;

    /**
     * Path to file containing custom traversal indices.
     * File should contain comma-separated integers (whitespace/newlines ignored).
     * Takes precedence over CustomTraversalString if non-empty.
     * Only used when TraversalPattern == Custom.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (EditCondition = "TraversalPattern == EDVSTraversalPattern::Custom"))
    FFilePath CustomTraversalFilePath;

    // --- Visualization ---

    /** Generate event frame render target for visualization. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    bool bGenerateEventFrame = true;

    /** Color for ON (positive) events. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (EditCondition = "bGenerateEventFrame"))
    FLinearColor PositiveColor = FLinearColor(0.0f, 0.0f, 1.0f, 1.0f);  // Blue

    /** Color for OFF (negative) events. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors", 
        meta = (EditCondition = "bGenerateEventFrame"))
    FLinearColor NegativeColor = FLinearColor(1.0f, 0.0f, 0.0f, 1.0f);  // Red

    /** Background color for event visualization. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors",
        meta = (EditCondition = "bGenerateEventFrame"))
    FLinearColor BackgroundColor = FLinearColor(0.0f, 0.0f, 0.0f, 1.0f);  // Black

    // --- Diagnostics ---

    /**
     * Write per-frame log-luminance delta statistics (mean, std, min, max) to
     * dvs_diagnostic.csv alongside event outputs. Use when spurious full-image
     * event bursts are suspected — if |mean_dL| exceeds the threshold on a frame,
     * the bursts are driven by a uniform scene-luminance shift (typically fast
     * sun/sky motion), not by per-pixel signal. Costs one synchronous HDR
     * readback per frame — fine for offline captures, disable for realtime.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Diagnostics")
    bool bEnableDiagnosticLog = false;

    /** Validate and clamp all config values */
    void Validate()
    {
        PositiveThreshold = FMath::Clamp(PositiveThreshold, 0.01f, 1.0f);
        NegativeThreshold = FMath::Clamp(NegativeThreshold, 0.01f, 1.0f);
        SigmaPositive = FMath::Clamp(SigmaPositive, 0.0f, 0.5f);
        SigmaNegative = FMath::Clamp(SigmaNegative, 0.0f, 0.5f);
        RefractoryPeriodNs = FMath::Clamp(RefractoryPeriodNs, 0LL, 100000000LL);
        LogEpsilon = FMath::Clamp(LogEpsilon, 0.0001f, 0.1f);
        MaxEventsPerFrame = FMath::Clamp(MaxEventsPerFrame, -1, 10000000);
        SigmaTimestamp = FMath::Clamp(SigmaTimestamp, 0.0f, 1.0f);
    }

    /** Whether the readback mode is asynchronous.
     *  @return true when ReadbackMode is EDVSReadbackMode::Async. */
    bool IsAsyncReadback() const { return ReadbackMode == EDVSReadbackMode::Async; }
    /** Whether GPU processing was asked for by name.
     *  @return true only when ProcessingMode is EDVSProcessingMode::GPU: false for Auto, even when
     *          Auto picks the GPU generator. */
    bool IsGPUProcessing() const { return ProcessingMode == EDVSProcessingMode::GPU; }

    /** Returns true if threshold mismatch is enabled (sigma > 0)
     *  @return true when SigmaPositive > 0 or SigmaNegative > 0 (a NaN sigma reads false). */
    bool HasThresholdMismatch() const { return SigmaPositive > 0.0f || SigmaNegative > 0.0f; }
    
    /** Returns true if stochastic timestamp jitter is enabled
     *  @return true when TimestampMode is Stochastic and SigmaTimestamp > 0. */
    bool HasTimestampJitter() const { return TimestampMode == EDVSTimestampMode::Stochastic && SigmaTimestamp > 0.0f; }

    /** Returns true if event count limit is enabled
     *  @return true when MaxEventsPerFrame > 0; false for 0 as well as -1. */
    bool HasEventLimit() const { return MaxEventsPerFrame > 0; };
};

// ============================================================================
// Pipeline Statistics
// ============================================================================

/**
 * Runtime statistics for the DVS processing pipeline.
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FDVSPipelineStats
{
    GENERATED_BODY()

    /** Total events generated since the generator started or the session began (its Reset) */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 TotalEventsGenerated = 0;

    /** Events in last batch */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 EventsLastBatch = 0;

    /** Average events per batch (exponential moving average) */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float AverageEventsPerBatch = 0.0f;

    /** Peak events in a single batch */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 PeakEventsPerBatch = 0;

    /** Ratio of positive to total events in the last batch (0.0-1.0; 0.5 for an empty one) */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float PositiveRatio = 0.5f;

    /** Number of batches that hit MaxEventsPerFrame limit */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 OverflowBatchCount = 0;

    /** Current pipeline latency in frames (0 for blocking, 1-2 for async) */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 PipelineLatencyFrames = 0;

    /** Number of batches currently in-flight (GPU async) */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 BatchesInFlight = 0;

    /** Batches the generator lost: a readback still not landed after its 5 s wait (a full queue, a flush), or one
     *  that could not be locked or copied. The sensor reports them as session_stats
     *  `generator_frames_dropped_incomplete`, with the frames it discarded unexported. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 FailedBatches = 0;

    /** Time spent on game thread per capture in milliseconds */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float GameThreadTimeMs = 0.0f;

    /** Average end-to-end latency from capture to events ready in milliseconds */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    float AverageLatencyMs = 0.0f;

    /** Events handed to an event output (any sink) since the session started or InitializeSensor:
     *  the sensor's count (UDVSSensor::GetDVSStats) */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 TotalEventsExported = 0;

    /** Non-empty batches handed to an event output since the session started or InitializeSensor:
     *  the sensor's count (UDVSSensor::GetDVSStats) */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int32 TotalBatchesExported = 0;

    /** Put every field back to its default (PositiveRatio to 0.5, the rest to 0). */
    void Reset()
    {
        *this = FDVSPipelineStats();
    }

    /** Fold one generated batch into the event statistics: TotalEventsGenerated,
     *  EventsLastBatch, PeakEventsPerBatch, PositiveRatio (this batch's alone),
     *  OverflowBatchCount and AverageEventsPerBatch (a moving average, weight 0.1 on this batch).
     *  The timing, in-flight, drop and export fields are not touched.
     *  @param Batch      The batch.
     *  @param MaxEvents  The config's MaxEventsPerFrame: when > 0, a batch of at least that many
     *                    events counts in OverflowBatchCount (one of exactly MaxEvents included). */
    void UpdateFromBatch(const FDVSEventBatch& Batch, int32 MaxEvents)
    {
        int32 Count = Batch.Num();
        TotalEventsGenerated += Count;
        EventsLastBatch = Count;
        PeakEventsPerBatch = FMath::Max(PeakEventsPerBatch, Count);
        PositiveRatio = Batch.GetPositiveRatio();
        
        if (MaxEvents > 0 && Count >= MaxEvents)
        {
            OverflowBatchCount++;
        }

        constexpr float Alpha = 0.1f;
        AverageEventsPerBatch = Alpha * Count + (1.0f - Alpha) * AverageEventsPerBatch;
    }
};