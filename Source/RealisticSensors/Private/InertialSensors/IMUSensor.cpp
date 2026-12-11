#include "InertialSensors/IMUSensor.h"
#include "Core/SensorOutput.h"
#include "Core/SensorMetadata.h"
#include "Core/LogCategories.h"
#include "Dom/JsonObject.h"

// ============================================================================
// Construction
// ============================================================================

UIMUSensor::UIMUSensor()
{
}

// ============================================================================
// Sensor Lifecycle
// ============================================================================

void UIMUSensor::InitializeSensor()
{
    Super::InitializeSensor();

    // Reset finite difference state: no sample yet (the first capture only takes one)
    PrevPosition = GetComponentLocation();
    PrevVelocity = FVector::ZeroVector;
    PrevRotation = GetComponentQuat();
    PrevSampleNs = INDEX_NONE;
    PrevDeltaTime = 0.0;
    bLastSampleHeld = false;
    WarmupFrames = 0;
    bLastReadingFull = false;
    FramesExported = 0;
    NoiseRNG.Initialize(Config.NoiseSeed);

    CurrentReading = FIMUReading();

    // A table still open (an init with no shutdown before it) is closed, and not counted.
    CloseSampleTable(/*bCountInSession*/ false);

    UE_LOG(LogRealisticSensors, Log,
        TEXT("IMUSensor: Initialized '%s' (gravity=%s, magnitude=%.3f m/s²)"),
        *GetSensorName(),
        Config.bIncludeGravity ? TEXT("on") : TEXT("off"),
        Config.GravityMagnitude);
}

void UIMUSensor::TeardownSensor()
{
    // The last rows go out with the table's close; what the file sink could not write it keeps
    // and retries, and says so itself.
    CloseSampleTable(/*bCountInSession*/ true);
    if (TableAccount.RowsPending > 0)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("IMUSensor: shutting down with %lld row(s) not yet in imu_data.csv (kept by the file sink and retried)"),
            TableAccount.RowsPending);
    }

    Super::TeardownSensor();
}

void UIMUSensor::OnRecordingSessionEnded()
{
    // The rows still buffered belong to the ending session, and the table is still at its
    // folder: close it, so they are written to ITS file. Before this hook a takeover (which
    // reroutes an initialized sensor without re-initializing it) flushed them into the NEXT
    // session's file. Nothing after this belongs to the ended session's table.
    CloseSampleTable(/*bCountInSession*/ true);

    // LAST: the final session_stats count that close (rows_written).
    Super::OnRecordingSessionEnded();
}

void UIMUSensor::ResetSessionStats()
{
    Super::ResetSessionStats();
    // The account from here on: what the table's file has got since now.
    StatsBaseline = TableAccount;
    RowsRefused = 0;
}

TSharedRef<FJsonObject> UIMUSensor::SessionStatsToJson() const
{
    TSharedRef<FJsonObject> Root = Super::SessionStatsToJson();
    // The FILE sink's account of this sensor's table (FSensorTableAccount, from the Emit result
    // of each row): 0 / 0 when "files" is not in the sensor's sink list — no file, no rows in it.
    Root->SetNumberField(TEXT("rows_written"), static_cast<double>(TableAccount.RowsWritten - StatsBaseline.RowsWritten));
    // rows_dropped is every row that will never be in the file, from three sources (the header
    // has the list): the file sink's drops for this table since the stats were reset — which
    // include rows of an EARLIER open of the same file given up when this one began — and rows
    // this sensor could not hand over at all.
    Root->SetNumberField(TEXT("rows_dropped"),
        static_cast<double>(TableAccount.RowsDropped - StatsBaseline.RowsDropped + RowsRefused));
    return Root;
}

void UIMUSensor::OnRecordingSessionStarted()
{
    Super::OnRecordingSessionStarted();

    // A session's first IMU row is the instant [this, this] with the warmup reading (ADR-0034),
    // in direct and reattach alike: the window start AND the finite-difference state reset
    // TOGETHER — a difference against the previous session's last sample would span the gap.
    PrevSampleNs = INDEX_NONE;
    PrevVelocity = FVector::ZeroVector;
    PrevDeltaTime = 0.0;
    bLastSampleHeld = false;
    WarmupFrames = 0;
    bLastReadingFull = false;
    // ...and the noise stream with them: a session's noise is a function of the seed and the
    // session's samples, whatever an earlier session drew.
    // Test: RealisticSensors.IMU.Repeat.NoiseFollowsTheSeed.
    NoiseRNG.Initialize(Config.NoiseSeed);

    // Rows emitted since the last session end (the sensor was captured with no session in
    // between) went to THEIR table: close it. They are of BEFORE this session: not this
    // session's rows_written. The next row opens this session's table, at this session's folder
    // (the file sink starts that file again: FFileSink::ClaimTableFile).
    CloseSampleTable(/*bCountInSession*/ false);
}

// ============================================================================
// ProcessCapture
// ============================================================================

bool UIMUSensor::ProcessCapture(const FSensorTimingInfo& TimingInfo)
{
    // ADR-0034 decision B: the reading is a finite difference over [previous sample, this
    // sample], so that window IS the row's capture_start_ns / capture_end_ns — measured from
    // this sensor's OWN previous sample (the one its Prev* state holds), never a nominal step.
    // The first sample has none: the window is the instant [this, this] and the reading is the
    // warmup's gravity-only one. Test: RealisticSensors.CaptureTime.IMUWindow.
    FSensorTimingInfo SampleTiming = TimingInfo;
    SampleTiming.CaptureStartNs = PrevSampleNs >= 0 ? FMath::Min(PrevSampleNs, TimingInfo.CaptureEndNs)
                                                    : TimingInfo.CaptureEndNs;
    const bool bHasPrevious = PrevSampleNs >= 0;
    PrevSampleNs = TimingInfo.CaptureEndNs;

    FTransform CurrentTransform = GetComponentTransform();
    ComputeIMUReading(CurrentTransform, bHasPrevious,
        static_cast<double>(SampleTiming.CaptureEndNs - SampleTiming.CaptureStartNs) / 1000000000.0);
    // A HELD row (a second sample at the same world time: window [T, T]) repeats the previous
    // reading and says so — `hold` in the CSV row and the frame metadata. Test: IMUWindow.
    bLastSampleHeld = bHasPrevious && SampleTiming.CaptureEndNs <= SampleTiming.CaptureStartNs;

    // The sample is one ROW of the table "IMU samples" (RS ADR-0040 step 5): typed values handed
    // to the sinks. The "files" sink keeps imu_data.csv from them — the header, the buffer and
    // FlushInterval, the row of a synchronous capture written at once, the retry and the cap
    // while the file cannot be written, the file started again for a new session; this sensor
    // writes no file. Tests: RealisticSensors.Sink.RowsFromIMU, .RowsBecomeTheTableFile,
    // RealisticSensors.CaptureTime.IMUSynchronousCaptureFlushesRow, ...Takeover.Imu*.
    if (TableBasePath.IsEmpty())
    {
        // NOTE: the table is PINNED to the export folder the sensor has when its first row is
        // emitted — not looked up per row, by which time the sensor may point at another
        // session's folder. Unpinned by the close (session end, the next session's start,
        // shutdown).
        TableBasePath = GetExportBasePath();
        TableAccount = FSensorTableAccount();
        StatsBaseline = FSensorTableAccount();
    }
    // A synchronous capture (FSensorTimingInfo::bSynchronous) must LAND before it returns, as a
    // camera's frame does: its row is written now, with every row buffered before it.
    EmitSample(SampleTiming, TimingInfo.bSynchronous, SampleColumns());

    // Export per-frame metadata (the same window as the row)
    TArray<FString> OutputFiles;
    ExportFrameMetadata(SampleTiming, OutputFiles);

    FramesExported++;

    return true;
}

void UIMUSensor::EmitSample(const FSensorTimingInfo& SampleTiming, bool bSynchronous, const TArray<FSensorRowColumn>& Columns)
{
    FSensorRows Rows;
    Rows.Columns = Columns;
    if (!Rows.AddRow({
            SampleTiming.CaptureStartNs,
            SampleTiming.CaptureEndNs,
            CurrentReading.Accelerometer.X,
            CurrentReading.Accelerometer.Y,
            CurrentReading.Accelerometer.Z,
            CurrentReading.Gyroscope.X,
            CurrentReading.Gyroscope.Y,
            CurrentReading.Gyroscope.Z,
            bLastSampleHeld ? 1 : 0 }))
    {
        // The row does not fit the table's columns (AddRow said which, as an Error): it cannot
        // be handed to any sink. That is a LOST row, and it is counted where a lost row is read
        // — rows_dropped — not only logged once per capture.
        // Test: RealisticSensors.Sink.RowsFromIMU ("a refused row").
        ++RowsRefused;
        return;
    }
    FSensorOutputRecord Row = FSensorOutput::MakeRowsRecord(*this, &SampleTiming, ESensorRowTable::ImuSamples,
        TEXT("imu_data"), MoveTemp(Rows));
    Row.ExportBasePath = TableBasePath;
    Row.TableFile.FlushEveryRecords = FlushInterval;
    Row.TableFile.MaxBufferedRows = MaxBufferedRows;
    Row.bSynchronous = bSynchronous;
    NoteTableAccount(FSensorOutput::Emit(*this, Row));
}

// ============================================================================
// IMU Computation
// ============================================================================

void UIMUSensor::ComputeIMUReading(const FTransform& CurrentTransform, bool bHasPrevious, double DeltaTime)
{
    const FVector CurrentPosition = CurrentTransform.GetLocation();  // cm
    const FQuat CurrentRotation = CurrentTransform.GetRotation();

    if (bHasPrevious && DeltaTime <= 0.0)
    {
        // NOTE: a second sample at the SAME world time (two captures in one tick) carries no
        // new information and cannot be differenced: hold the previous reading and history.
        return;
    }

    if (!bHasPrevious)
    {
        // First sample: history only. Accelerometer = gravity, gyroscope = zero (README_IMU
        // "Warmup", frame 0); the velocity is unknown until a second sample exists.
        PrevPosition = CurrentPosition;
        PrevRotation = CurrentRotation;
        PrevVelocity = FVector::ZeroVector;
        WarmupFrames = 0;
        bLastReadingFull = false;
    }

    // --- Accelerometer (finite difference, 2nd order) ---

    // Velocity in cm/s (zero on the first sample: no displacement yet)
    FVector CurrentVelocity = bHasPrevious ? (CurrentPosition - PrevPosition) / DeltaTime : FVector::ZeroVector;

    FVector AccelWorld = FVector::ZeroVector;
    // The one condition for a full reading; per-frame `warmup_complete` reports THIS (a hold
    // row, which returns above, repeats the previous reading and so keeps its flag).
    bLastReadingFull = WarmupFrames >= 2 && PrevDeltaTime > 0.0;
    if (bLastReadingFull)
    {
        // Three samples, two velocities: PrevVelocity is the mean over the previous window and
        // CurrentVelocity over this one, so they sit at the two windows' MIDPOINTS, (PrevDeltaTime
        // + DeltaTime) / 2 apart — exact for constant acceleration whatever the two windows are
        // (dividing by this window alone read 0.58 a across a 6-step skip). cm/s² -> m/s².
        // Test: RealisticSensors.CaptureTime.IMUReadingsAcrossSkip.
        AccelWorld = ((CurrentVelocity - PrevVelocity) / (0.5 * (PrevDeltaTime + DeltaTime))) * 0.01;
    }

    // Add gravity (proper acceleration: stationary sensor measures +g upward)
    if (Config.bIncludeGravity)
    {
        AccelWorld.Z += Config.GravityMagnitude;
    }

    // Transform to sensor body frame
    FVector AccelLocal = CurrentRotation.UnrotateVector(AccelWorld);

    // --- Gyroscope (finite difference, 1st order) ---

    FVector GyroLocal = FVector::ZeroVector;
    if (WarmupFrames >= 1)
    {
        FQuat DeltaQuat = CurrentRotation * PrevRotation.Inverse();

        // Ensure shortest path (quaternion double-cover)
        if (DeltaQuat.W < 0.0f)
        {
            DeltaQuat = FQuat(-DeltaQuat.X, -DeltaQuat.Y, -DeltaQuat.Z, -DeltaQuat.W);
        }

        FVector Axis;
        float Angle;
        DeltaQuat.ToAxisAndAngle(Axis, Angle);

        // Angular velocity in world frame (rad/s)
        FVector GyroWorld = Axis * Angle / DeltaTime;

        // Transform to sensor body frame
        GyroLocal = CurrentRotation.UnrotateVector(GyroWorld);
    }

    // --- Apply noise ---

    if (Config.AccelerometerNoise.HasNoise())
    {
        AccelLocal = ApplyNoise(AccelLocal, Config.AccelerometerNoise);
    }
    if (Config.GyroscopeNoise.HasNoise())
    {
        GyroLocal = ApplyNoise(GyroLocal, Config.GyroscopeNoise);
    }

    // --- Store reading ---

    CurrentReading.Accelerometer = AccelLocal;
    CurrentReading.Gyroscope = GyroLocal;

    // --- Update history ---

    PrevVelocity = CurrentVelocity;
    PrevPosition = CurrentPosition;
    PrevRotation = CurrentRotation;
    PrevDeltaTime = bHasPrevious ? DeltaTime : 0.0;

    if (WarmupFrames < 2)
    {
        WarmupFrames++;
    }
}

FVector UIMUSensor::ApplyNoise(const FVector& Value, const FIMUNoiseConfig& NoiseConfig)
{
    FVector Result = Value + NoiseConfig.ConstantBias;

    if (NoiseConfig.WhiteNoiseSigma > 0.0f)
    {
        // Box-Muller transform for Gaussian noise, from this sensor's seeded stream (the
        // engine's global generator made two identical runs write different readings).
        auto RandGaussian = [this]() -> float
        {
            float U1 = FMath::Max(NoiseRNG.FRand(), 1e-8f);
            float U2 = NoiseRNG.FRand();
            return FMath::Sqrt(-2.0f * FMath::Loge(U1)) * FMath::Cos(2.0f * PI * U2);
        };

        Result.X += RandGaussian() * NoiseConfig.WhiteNoiseSigma;
        Result.Y += RandGaussian() * NoiseConfig.WhiteNoiseSigma;
        Result.Z += RandGaussian() * NoiseConfig.WhiteNoiseSigma;
    }

    return Result;
}

// ============================================================================
// The table of samples
// ============================================================================

TArray<FSensorRowColumn> UIMUSensor::SampleColumns()
{
    // The columns of imu_data.csv, with the text form each always had: the two times as
    // integers, the six readings with six decimals ("%.6f"), hold as 0 / 1.
    return {
        FSensorRowColumn::Integer(TEXT("capture_start_ns")),
        FSensorRowColumn::Integer(TEXT("capture_end_ns")),
        FSensorRowColumn::Float(TEXT("accel_x"), 6),
        FSensorRowColumn::Float(TEXT("accel_y"), 6),
        FSensorRowColumn::Float(TEXT("accel_z"), 6),
        FSensorRowColumn::Float(TEXT("gyro_x"), 6),
        FSensorRowColumn::Float(TEXT("gyro_y"), 6),
        FSensorRowColumn::Float(TEXT("gyro_z"), 6),
        FSensorRowColumn::Integer(TEXT("hold")),
    };
}

void UIMUSensor::NoteTableAccount(const FSensorEmitResult& Result)
{
    if (const FSensorTableAccount* Account = Result.FindTableAccount(FName(RS::FileSinkName)))
    {
        TableAccount = *Account;
    }
}

void UIMUSensor::CloseSampleTable(bool bCountInSession)
{
    if (TableBasePath.IsEmpty())
    {
        return;   // no row since the last close: no table is open
    }
    FSensorRows NoRows;
    NoRows.Columns = SampleColumns();
    FSensorOutputRecord Close = FSensorOutput::MakeRowsRecord(*this, nullptr, ESensorRowTable::ImuSamples,
        TEXT("imu_data"), MoveTemp(NoRows));
    Close.ExportBasePath = TableBasePath;
    Close.TableFile.FlushEveryRecords = FlushInterval;
    Close.TableFile.MaxBufferedRows = MaxBufferedRows;
    Close.bClosesTable = true;
    const FSensorEmitResult Result = FSensorOutput::Emit(*this, Close);
    if (bCountInSession)
    {
        NoteTableAccount(Result);
    }
    else
    {
        TableAccount = FSensorTableAccount();
        StatsBaseline = FSensorTableAccount();
    }
    TableBasePath.Empty();
}

FSensorWarmup UIMUSensor::ComputeWarmup() const
{
    // A session's first two rows are not full readings (ComputeIMUReading, WarmupFrames): row 0
    // has no previous sample (gravity only, zero gyroscope), row 1 has one velocity and so no
    // acceleration yet (gravity only; its gyroscope is real). Row 2 on is a full reading, and the
    // first whose per-frame `warmup_complete` is true (bLastReadingFull).
    // NOTE: counted in DISTINCT sample times. A hold row (a second capture at one world time)
    // adds no sample, so a hold among the first rows pushes the first full reading one row later
    // than this declares; `warmup_complete` stays false until it.
    // Test: RealisticSensors.CaptureTime.IMUWarmupCompleteMatchesDeclaration.
    FSensorWarmup Warmup;
    Warmup.Frames = 2;
    return Warmup;
}

// ============================================================================
// Metadata
// ============================================================================

void UIMUSensor::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Super::PopulateConfigMetadata(Builder);

    TSharedPtr<FJsonObject> IMUConfigObj = MakeShared<FJsonObject>();
    IMUConfigObj->SetBoolField(TEXT("include_gravity"), Config.bIncludeGravity);
    IMUConfigObj->SetNumberField(TEXT("gravity_magnitude"), Config.GravityMagnitude);

    // Accelerometer noise
    TSharedPtr<FJsonObject> AccelNoise = MakeShared<FJsonObject>();
    AccelNoise->SetNumberField(TEXT("white_noise_sigma"), Config.AccelerometerNoise.WhiteNoiseSigma);
    TArray<TSharedPtr<FJsonValue>> AccelBias;
    AccelBias.Add(MakeShared<FJsonValueNumber>(Config.AccelerometerNoise.ConstantBias.X));
    AccelBias.Add(MakeShared<FJsonValueNumber>(Config.AccelerometerNoise.ConstantBias.Y));
    AccelBias.Add(MakeShared<FJsonValueNumber>(Config.AccelerometerNoise.ConstantBias.Z));
    AccelNoise->SetArrayField(TEXT("constant_bias"), AccelBias);
    IMUConfigObj->SetObjectField(TEXT("accelerometer_noise"), AccelNoise);

    // Gyroscope noise
    TSharedPtr<FJsonObject> GyroNoise = MakeShared<FJsonObject>();
    GyroNoise->SetNumberField(TEXT("white_noise_sigma"), Config.GyroscopeNoise.WhiteNoiseSigma);
    TArray<TSharedPtr<FJsonValue>> GyroBias;
    GyroBias.Add(MakeShared<FJsonValueNumber>(Config.GyroscopeNoise.ConstantBias.X));
    GyroBias.Add(MakeShared<FJsonValueNumber>(Config.GyroscopeNoise.ConstantBias.Y));
    GyroBias.Add(MakeShared<FJsonValueNumber>(Config.GyroscopeNoise.ConstantBias.Z));
    GyroNoise->SetArrayField(TEXT("constant_bias"), GyroBias);
    IMUConfigObj->SetObjectField(TEXT("gyroscope_noise"), GyroNoise);
    IMUConfigObj->SetNumberField(TEXT("noise_seed"), Config.NoiseSeed);

    Builder.AddCustomObject(TEXT("imu_config"), IMUConfigObj);
    Builder.AddCustomField(TEXT("csv_flush_interval"), static_cast<double>(FlushInterval));

    // Units documentation
    TSharedPtr<FJsonObject> Units = MakeShared<FJsonObject>();
    Units->SetStringField(TEXT("accelerometer"), TEXT("m/s^2"));
    Units->SetStringField(TEXT("gyroscope"), TEXT("rad/s"));
    Units->SetStringField(TEXT("capture_time"), TEXT("nanoseconds (world time; capture_start_ns..capture_end_ns = the finite-difference window)"));
    Units->SetStringField(TEXT("coordinate_frame"), TEXT("sensor_body (local)"));
    Builder.AddCustomObject(TEXT("units"), Units);
}

void UIMUSensor::PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const
{
    Super::PopulateFrameMetadata(TimingInfo, Builder);

    // Accelerometer
    TArray<TSharedPtr<FJsonValue>> AccelArray;
    AccelArray.Add(MakeShared<FJsonValueNumber>(CurrentReading.Accelerometer.X));
    AccelArray.Add(MakeShared<FJsonValueNumber>(CurrentReading.Accelerometer.Y));
    AccelArray.Add(MakeShared<FJsonValueNumber>(CurrentReading.Accelerometer.Z));
    Builder.GetJsonObject()->SetArrayField(TEXT("accelerometer"), AccelArray);

    // Gyroscope
    TArray<TSharedPtr<FJsonValue>> GyroArray;
    GyroArray.Add(MakeShared<FJsonValueNumber>(CurrentReading.Gyroscope.X));
    GyroArray.Add(MakeShared<FJsonValueNumber>(CurrentReading.Gyroscope.Y));
    GyroArray.Add(MakeShared<FJsonValueNumber>(CurrentReading.Gyroscope.Z));
    Builder.GetJsonObject()->SetArrayField(TEXT("gyroscope"), GyroArray);

    // True from the first row whose acceleration is a real finite difference: false on exactly
    // the rows sensor_config.json declares as warm-up (`warmup_frames`, ComputeWarmup).
    Builder.AddCustomField(TEXT("warmup_complete"), bLastReadingFull);
    // true: a second sample at the same world time — the window is [T, T] and the reading is
    // the previous one, repeated (no time passed to difference over).
    Builder.AddCustomField(TEXT("hold"), bLastSampleHeld);
}
