#pragma once

#include "CoreMinimal.h"
#include "Core/SensorBase.h"
#include "Core/SensorSink.h"
#include "IMUSensor.generated.h"

struct FSensorEmitResult;

/**
 * FIMUNoiseConfig
 *
 * Optional noise model applied independently to accelerometer and gyroscope.
 * All defaults to zero (ideal sensor). Set non-zero to simulate realistic IMU noise.
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FIMUNoiseConfig
{
    GENERATED_BODY()

    /** Gaussian white noise standard deviation, per axis per sample, in the reading's unit (m/s²
     *  for the accelerometer, rad/s for the gyroscope). 0 = none. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "IMU Noise",
        meta = (ClampMin = "0.0"))
    float WhiteNoiseSigma = 0.0f;

    /** Constant bias offset (sensor manufacturing error), added to every reading in the body
     *  frame, in the reading's unit (m/s² or rad/s). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "IMU Noise")
    FVector ConstantBias = FVector::ZeroVector;

    /** Whether the sensor applies this noise model (bias and white noise) to its axis. Any
     *  non-zero bias counts, however small: IsNearlyZero's 1e-4 per component dropped a gyroscope
     *  bias of up to about 21 deg/h per axis without a word (testbed 2.1i).
     *  Test: RealisticSensors.IMU.Noise.SmallBiasIsApplied.
     *  @return true when WhiteNoiseSigma > 0 or any ConstantBias component is not exactly zero. */
    bool HasNoise() const { return WhiteNoiseSigma > 0.0f || !ConstantBias.IsZero(); }
};

/**
 * FIMUConfig
 *
 * An IMU's gravity and noise settings: whether the accelerometer includes gravity, its
 * magnitude, one noise model for the accelerometer and one for the gyroscope (each applied to
 * all three axes), and the noise seed.
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FIMUConfig
{
    GENERATED_BODY()

    /**
     * Include gravity in accelerometer output.
     * When true (default), a level sensor at rest reads (0, 0, +GravityMagnitude) m/s² — matching real IMU behavior.
     * When false, outputs pure coordinate acceleration only.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "IMU")
    bool bIncludeGravity = true;

    /** Gravity magnitude in m/s². Default 9.80665 (standard gravity). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "IMU",
        meta = (EditCondition = "bIncludeGravity", ClampMin = "0.0", ClampMax = "30.0"))
    float GravityMagnitude = 9.80665f;

    /** Accelerometer noise model. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "IMU")
    FIMUNoiseConfig AccelerometerNoise;

    /** Gyroscope noise model. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "IMU")
    FIMUNoiseConfig GyroscopeNoise;

    /**
     * Seed of this sensor's noise stream (the white noise of both models). The stream restarts
     * from it at InitializeSensor and at every session start, so a session's noise depends only
     * on the seed and the session's samples: same seed, same motion, same rows. Written to
     * sensor_config.json as `imu_config.noise_seed`. Only used when a WhiteNoiseSigma is set.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "IMU")
    int32 NoiseSeed = 12345;
};

/**
 * FIMUReading
 *
 * Single IMU measurement in sensor body frame.
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FIMUReading
{
    GENERATED_BODY()

    /** Linear acceleration in sensor body frame (m/s²). Includes gravity if configured. */
    UPROPERTY(BlueprintReadOnly, Category = "IMU")
    FVector Accelerometer = FVector::ZeroVector;

    /** Angular velocity in sensor body frame (rad/s). */
    UPROPERTY(BlueprintReadOnly, Category = "IMU")
    FVector Gyroscope = FVector::ZeroVector;
};

/**
 * UIMUSensor
 *
 * Simulated Inertial Measurement Unit (accelerometer + gyroscope).
 * Computes linear acceleration and angular velocity from component transform
 * via finite differencing, outputs in sensor body frame.
 *
 * UNITS:
 *   Accelerometer: m/s² (UE5 cm converted internally)
 *   Gyroscope:     rad/s
 *   Capture time:  world-time nanoseconds (ADR-0034 decision B) — each row and each frame's
 *                  metadata carry capture_start_ns (this sensor's previous sample) and
 *                  capture_end_ns (this sample): the window the finite difference spans.
 *                  The first sample's window is the instant [this, this].
 *
 * OUTPUT:
 *   imu_data.csv:    Accumulated CSV, columns capture_start_ns,capture_end_ns,accel_x..gyro_z
 *                    plus `hold` (1 = a second sample at the same world time, the previous
 *                    reading repeated over the window [T, T]); one row per frame, flushed
 *                    every FlushInterval frames
 *   metadata/<framenumber>.json: Per-frame JSON with IMU readings (standard sensor metadata)
 *   sensor_config.json: Static configuration
 *
 * NOTES:
 *   - Warm-up: the accelerometer reads gravity alone (zero without bIncludeGravity), plus any
 *     bias and noise, on a session's first 2 samples, and the gyroscope zero on its first; a hold
 *     row repeats the reading before it and does not count (finite difference warmup)
 *   - Gravity is included by default: a level sensor at rest reads (0, 0, +9.81) m/s²
 *   - All readings are in sensor local (body) frame, matching real IMU convention
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UIMUSensor : public USensorBase
{
    GENERATED_BODY()

public:
    UIMUSensor();

    // ========================================================================
    // USensorBase Interface
    // ========================================================================

    virtual ESensorType GetSensorType() const override { return ESensorType::IMU; }

    //~ ========================================================================
    //~ Configuration
    //~ ========================================================================

    /** The IMU's gravity and noise settings (FIMUConfig). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors")
    FIMUConfig Config;

    /**
     * Write buffered CSV rows to disk every N frames.
     * 0 = only at a recording session's end or at shutdown (both always flush). Lower
     * values = more crash-safe and real-time accessible. A SYNCHRONOUS capture (a Manual
     * session's `capture`, or bSynchronousCapture on the owner) writes its row at once,
     * whatever this says. The rows are buffered and written by the FILE sink (imu_data.csv is
     * its file: FFileSink "TABLES"); this value rides each row's record
     * (FSensorTableFileHints::FlushEveryRecords), so a change takes effect with the next row.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Export",
        meta = (ClampMin = "0"))
    int32 FlushInterval = 100;

    /**
     * Most rows held in memory while writes fail. Beyond it the OLDEST rows are dropped
     * (one Error per streak, the count reported when a write lands) — a file that stays
     * unwritable must not grow the buffer without bound. 0 = no cap. The file sink's buffer:
     * it rides each row's record (FSensorTableFileHints::MaxBufferedRows).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Export",
        meta = (ClampMin = "0"))
    int32 MaxBufferedRows = 100000;

    //~ ========================================================================
    //~ Current Reading (live values, updated each capture)
    //~ ========================================================================

    /** The last capture's reading, body frame: accelerometer m/s², gyroscope rad/s. Zero after
     *  InitializeSensor; a hold capture (a second one at the same world time) leaves it as it was.
     *  Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    FIMUReading CurrentReading;

    //~ ========================================================================
    //~ Statistics
    //~ ========================================================================

    /** Captures this sensor processed since InitializeSensor (not reset by a session start): one
     *  per capture, whether or not its row reached a file. Blueprint only. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors")
    int64 FramesExported = 0;

protected:
    virtual void InitializeSensor() override;
    virtual void TeardownSensor() override;
    virtual void OnRecordingSessionStarted() override;
    virtual void OnRecordingSessionEnded() override;
    virtual bool ProcessCapture(const FSensorTimingInfo& TimingInfo) override;

    // Metadata
    virtual void PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const override;
    virtual void PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const override;
    /** Two frames: the finite differences need two prior samples (see the NOTES above). */
    virtual FSensorWarmup ComputeWarmup() const override;
    /** The base's account plus the table's rows.
     *  `rows_written`: this session's rows that landed in imu_data.csv (the session-end flush
     *  included) — the FILE sink's account of the table (FSensorTableAccount, read from each
     *  row's Emit result); 0 when "files" is not in the sink list.
     *  `rows_dropped`: rows that will NEVER be in the file. It is the sum of
     *    (a) this session's rows lost to the MaxBufferedRows cap while the file could not be
     *        written;
     *    (b) rows of an EARLIER session or open of the same file that were kept after a failed
     *        final write and then given up — because this session started the file again, or
     *        its owner started this session in the same folder. They are counted at the file's
     *        next open, so they appear HERE, in the session that superseded them, not in the
     *        session that emitted them (FFileSink::DropOrphan);
     *    (c) rows this sensor could not hand to any sink (a value that does not fit its column:
     *        EmitSample), with or without "files" in the list.
     *  So `frames_exported - rows_written - rows_dropped` is what was still unwritten at the
     *  session's end (kept by the file sink and retried) ONLY when (b) is 0; with (b) in it the
     *  difference can be negative.
     *  Tests: RealisticSensors.SensorBase.SessionStats.NonCameraLifecycle, RealisticSensors.Sink.RowsFromIMU,
     *  RealisticSensors.DrivenBy.ImuOrphanSupersededByControllerRestart. */
    virtual TSharedRef<FJsonObject> SessionStatsToJson() const override;
    virtual void ResetSessionStats() override;

private:
    // Finite difference state (world space, in UE5 cm)
    FVector PrevPosition = FVector::ZeroVector;
    FVector PrevVelocity = FVector::ZeroVector;
    FQuat PrevRotation = FQuat::Identity;
    /** World time (ns) of the previous sample — the start of the next row's window
     *  (ADR-0034 decision B). INDEX_NONE = no sample since InitializeSensor. */
    int64 PrevSampleNs = INDEX_NONE;
    /** The previous sample's window (s): the accelerometer's divisor is the mean of it and
     *  this window. 0 = no previous window. */
    double PrevDeltaTime = 0.0;
    /** The last sample was a hold (same world time as its predecessor). */
    bool bLastSampleHeld = false;
    int32 WarmupFrames = 0;
    /** The reading in CurrentReading is a FULL one: its acceleration is a real finite difference
     *  (three samples). False on a session's warm-up rows — the frames `warmup_frames` declares
     *  (ComputeWarmup) — and what per-frame `warmup_complete` writes. NOT `WarmupFrames >= 2`
     *  read after the reading: that count has already been advanced by then, so it said
     *  "complete" on the second row, whose accelerometer is still gravity alone.
     *  Test: RealisticSensors.CaptureTime.IMUWarmupCompleteMatchesDeclaration. */
    bool bLastReadingFull = false;

    /** The table "IMU samples" this sensor has open: the export folder its rows are emitted
     *  with, pinned when the FIRST row since the last close is emitted — not looked up per row,
     *  by which time the sensor may point at another session. Empty = no table open. Closed
     *  (and unpinned) at OnRecordingSessionEnded, at the next session's start and at shutdown. */
    FString TableBasePath;

    /** The file sink's account of the open table, as of the last record emitted (rows in the
     *  file, rows the cap dropped, rows pending), and what it read when the session's stats were
     *  last reset: session_stats rows_written / rows_dropped are the difference. */
    FSensorTableAccount TableAccount;
    FSensorTableAccount StatsBaseline;
    /** Rows AddRow refused since the stats were last reset: in rows_dropped (EmitSample). */
    int64 RowsRefused = 0;

    /** The columns of the table: names, types and the text form imu_data.csv has always had. */
    static TArray<FSensorRowColumn> SampleColumns();
    void NoteTableAccount(const FSensorEmitResult& Result);
    /** Emit the current reading as one row of the table whose columns are Columns
     *  (SampleColumns() in production; the test passes columns the row does not fit). A row
     *  FSensorRows::AddRow refuses is not emitted and is counted in rows_dropped. */
    void EmitSample(const FSensorTimingInfo& SampleTiming, bool bSynchronous, const TArray<FSensorRowColumn>& Columns);
    /** Emit the record that closes the open table (the file sink writes out what it holds).
     *  bCountInSession: the close's account is this session's (session end, shutdown); false
     *  for rows of BEFORE a session, closed at its start. No-op when no table is open. */
    void CloseSampleTable(bool bCountInSession);

    /** bHasPrevious: a sample exists to difference against; DeltaTime (s) = this sample's
     *  window, end - start. The gyroscope differences over this window; the accelerometer is a
     *  three-sample difference over this window and the previous one. */
    void ComputeIMUReading(const FTransform& CurrentTransform, bool bHasPrevious, double DeltaTime);

    /** The IMU reading tests drive ComputeIMUReading; a friend is the narrower change. */
    friend class FRSCaptureTimeIMUWindowTest;
    friend class FRSCaptureTimeIMUReadingsTest;
    /** Drives ComputeIMUReading with a bias and no white noise (RealisticSensors.IMU.Noise.SmallBiasIsApplied). */
    friend class FRSIMUNoiseSmallBiasTest;
    /** Reads the session's account as the sensor writes it (RealisticSensors.Sink.RowsFromIMU). */
    friend class FRSSinkRowsFromIMUTest;
    /** Bias, then white noise drawn from NoiseRNG: accelerometer X, Y, Z, then gyroscope X, Y, Z,
     *  each sample. A hold row draws nothing (it repeats the previous reading). */
    FVector ApplyNoise(const FVector& Value, const FIMUNoiseConfig& NoiseConfig);

    /** This sensor's own noise stream, seeded from Config.NoiseSeed at InitializeSensor and at
     *  every session start — never the engine's global generator, whose state depends on
     *  everything else that drew from it. Test: RealisticSensors.IMU.Repeat.NoiseFollowsTheSeed. */
    FRandomStream NoiseRNG;
};
