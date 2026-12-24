#include "LiDARSensors/LiDARSensor.h"
#include "Core/SensorOutput.h"
#include "LiDARSensors/LiDARSensorPreset.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorMetadata.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/LogCategories.h"
#include "Engine/World.h"
#include "Components/MeshComponent.h"
#include "CollisionQueryParams.h"
#include "Dom/JsonObject.h"
#include "Async/ParallelFor.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes
#include "DrawDebugHelpers.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "NiagaraDataInterfaceArrayFunctionLibrary.h"

// ============================================================================
// Construction
// ============================================================================

ULiDARSensor::ULiDARSensor()
{
    SetRecommendedDefaults();
}

// ============================================================================
// Configuration
// ============================================================================

namespace
{
    /** Every field a LiDAR preset sets: its dotted property path on the sensor, and the write that stamps it.
     *  THE one list: ULiDARSensor::ApplyPreset runs each write and GetPresetOwnedPathsFor lists each path, so
     *  the fields a preset locks are the fields it stamps (testbed 2.1d T5, E1). Visit is called as
     *  Visit(Path, Write), Write as Write(Sensor). */
    template <typename FVisit>
    void ForEachPresetField(const ULiDARSensorPreset& Preset, FVisit&& Visit)
    {
        Visit(TEXT("ScanConfig.ScanMode"), [&Preset](ULiDARSensor& S) { S.ScanConfig.ScanMode = Preset.ScanMode; });
        Visit(TEXT("ScanConfig.Channels"), [&Preset](ULiDARSensor& S) { S.ScanConfig.Channels = Preset.Channels; });
        Visit(TEXT("ScanConfig.UpperFOV"), [&Preset](ULiDARSensor& S) { S.ScanConfig.UpperFOV = Preset.UpperFOV; });
        Visit(TEXT("ScanConfig.LowerFOV"), [&Preset](ULiDARSensor& S) { S.ScanConfig.LowerFOV = Preset.LowerFOV; });
        Visit(TEXT("ScanConfig.HorizontalFOV"), [&Preset](ULiDARSensor& S) { S.ScanConfig.HorizontalFOV = Preset.HorizontalFOV; });
        Visit(TEXT("ScanConfig.RotationFrequency"), [&Preset](ULiDARSensor& S) { S.ScanConfig.RotationFrequency = Preset.RotationFrequency; });
        Visit(TEXT("ScanConfig.IntegrationPeriod"), [&Preset](ULiDARSensor& S) { S.ScanConfig.IntegrationPeriod = Preset.IntegrationPeriod; });
        Visit(TEXT("ScanConfig.PointsPerSecond"), [&Preset](ULiDARSensor& S) { S.ScanConfig.PointsPerSecond = Preset.PointsPerSecond; });
        Visit(TEXT("ScanConfig.MaxRange"), [&Preset](ULiDARSensor& S) { S.ScanConfig.MaxRange = Preset.MaxRangeM * 100.0f; });  // meters -> cm
        Visit(TEXT("ScanConfig.MinRange"), [&Preset](ULiDARSensor& S) { S.ScanConfig.MinRange = Preset.MinRangeM * 100.0f; });
    }
}

void ULiDARSensor::ApplyPreset()
{
    if (!SensorPreset)
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("LiDARSensor: No preset assigned"));
        return;
    }

    ForEachPresetField(*SensorPreset, [this](const TCHAR*, auto&& Write) { Write(*this); });
    // Never empty once a preset is applied: a preset with no ModelName is named by its asset.
    AppliedPresetName = SensorPreset->ModelName.IsEmpty() ? SensorPreset->GetName() : SensorPreset->ModelName;

    UE_LOG(LogRealisticSensors, Log,
        TEXT("LiDARSensor: Applied preset '%s' (%d ch, %.0f deg, %d pts/s, %.0fm)"),
        *SensorPreset->ModelName,
        ScanConfig.Channels,
        ScanConfig.GetVerticalFOV(),
        ScanConfig.PointsPerSecond,
        SensorPreset->MaxRangeM);
}

TArray<FString> ULiDARSensor::GetPresetOwnedPaths() const
{
    return GetPresetOwnedPathsFor(SensorPreset);
}

FObjectPropertyBase* ULiDARSensor::GetPresetProperty() const
{
    static FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(ULiDARSensor::StaticClass(), GET_MEMBER_NAME_CHECKED(ULiDARSensor, SensorPreset));
    return Property;
}

TArray<FString> ULiDARSensor::GetPresetOwnedPathsFor(const UObject* Preset) const
{
    TArray<FString> Paths;
    if (const ULiDARSensorPreset* LidarPreset = Cast<ULiDARSensorPreset>(Preset))
    {
        ForEachPresetField(*LidarPreset, [&Paths](const TCHAR* Path, auto&&) { Paths.Add(Path); });
    }
    return Paths;
}

#if WITH_EDITOR
void ULiDARSensor::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
    Super::PostEditChangeProperty(PropertyChangedEvent);

    // A preset assigned in the editor is stamped at once, so the fields it owns — read-only from now
    // (CanEditChange) — show the values in force, not the ones it replaces at the next init.
    if (PropertyChangedEvent.MemberProperty && PropertyChangedEvent.MemberProperty == GetPresetProperty() && SensorPreset)
    {
        ApplyPreset();
    }
    if (PropertyChangedEvent.MemberProperty && PropertyChangedEvent.MemberProperty->GetFName() == GET_MEMBER_NAME_CHECKED(ULiDARSensor, LabelConfig))
    {
        FollowLabelSwitch();
    }
}

bool ULiDARSensor::CanEditChange(const FProperty* InProperty) const
{
    return Super::CanEditChange(InProperty)
        && !FSensorInterfaceUtils::GetPresetOwnedProperties(this, SensorPreset).Contains(InProperty);
}
#endif

void ULiDARSensor::SetRecommendedDefaults()
{
    Outputs.Empty();
    Outputs.Add(FLiDAROutputConfig(true, TEXT("raw"), ELiDAROutputType::PointCloudCSV));
    Outputs.Add(FLiDAROutputConfig(true, TEXT("raw_labeled"), ELiDAROutputType::SemanticLabels));

    PreviewNiagaraSystem = TSoftObjectPtr<UNiagaraSystem>(
        FSoftObjectPath(TEXT("/RealisticSensors/FX/NS_LiDARScanPreview.NS_LiDARScanPreview")));
}

// ============================================================================
// Sensor Lifecycle
// ============================================================================

void ULiDARSensor::InitializeSensor()
{
    // A sensor initialized again while it runs starts its counts and Warnings again below: what is in flight goes out
    // before that. Nothing is, at a first init.
    Pipeline.FlushFrameWorker();

    // Apply preset if assigned.
    // NOTE: BEFORE the base initializes: the base writes sensor_config.json, which must describe
    // the scan this sensor makes (`scan_config` beside `preset`). A sensor that joins a running
    // session, or one in Manual mode, writes no later config.
    // Test: RealisticSensors.DrivenBy.LiDARConfigCarriesPresetFromInit.
    AppliedPresetName.Reset();
    if (SensorPreset)
    {
        ApplyPreset();
    }

    // With semantic labels on, the LiDAR reads labels: it joins the world's label readers before it writes anything, so
    // the world labels every mesh from its tags while it lives (RS ADR-0051). A data asset of its own that is not the
    // world's refuses the start (one Error, not initialized).
    // NOTE: a switch after the start is followed too: configure_sensor of a LabelConfig key and an editor edit of
    // LabelConfig call FollowLabelSwitch at the write, and every capture first compares the switch with the sensor's place
    // among the readers (ProcessCapture), so a plain write (a Blueprint set, C++, a sequencer track) joins or leaves at the
    // next capture.
    bWarnedLabelsNoReader = false;
    bLabelJoinRefused = false;
    bLabelJoinRefusedForWorldList = false;
    RefusedLabelPaletteAsset = FObjectKey();
    if (!bIsInitialized && LabelConfig.bEnableSemanticLabels)
    {
        if (USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr)
        {
            FString Refusal;
            if (!Subsystem->AddLabelReader(this, ERsLabelReaderUse::Lidar, LabelConfig.PaletteAsset, FString(), Refusal))
            {
                return;
            }
        }
    }

    Super::InitializeSensor();

    FramesExported = 0;
    LastPointCount = 0;
    ResetScanState();

    // Scan preview: allocate ring buffer and create Niagara component
    if (bShowScanPreview)
    {
        UNiagaraSystem* System = PreviewNiagaraSystem.LoadSynchronous();
        if (System && GetOwner())
        {
            PreviewPositions.SetNumZeroed(PreviewMaxPoints);
            PreviewColors.SetNumZeroed(PreviewMaxPoints);
            PreviewWriteIndex = 0;
            PreviewPointCount = 0;

            PreviewNiagaraComponent = NewObject<UNiagaraComponent>(GetOwner());
            PreviewNiagaraComponent->SetupAttachment(this);
            PreviewNiagaraComponent->SetAsset(System);
            PreviewNiagaraComponent->SetAutoActivate(true);
            PreviewNiagaraComponent->RegisterComponent();
        }
        else if (!System)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("LiDARSensor '%s': bShowScanPreview enabled but PreviewNiagaraSystem is not set"),
                *GetSensorName());
        }
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("LiDARSensor: Initialized '%s' (%d channels, %.0f deg FOV, %d pts/s, %.0fm range)"),
        *GetSensorName(),
        ScanConfig.Channels,
        ScanConfig.GetVerticalFOV(),
        ScanConfig.PointsPerSecond,
        ScanConfig.MaxRange / 100.0f);
}

void ULiDARSensor::TeardownSensor()
{
    // The frames in the frame worker go out first, under the identity their capture recorded, before the export queue
    // is flushed (USensorBase::TeardownSensor).
    Pipeline.FlushFrameWorker();

    // Scan preview cleanup
    if (PreviewNiagaraComponent)
    {
        PreviewNiagaraComponent->DestroyComponent();
        PreviewNiagaraComponent = nullptr;
    }
    PreviewPositions.Empty();
    PreviewColors.Empty();
    PreviewWriteIndex = 0;
    PreviewPointCount = 0;

    FramePoints.Empty();
    Super::TeardownSensor();

    // Last: no longer a label reader; the last one's leave puts every mesh's own values back (RS ADR-0051).
    if (USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr)
    {
        Subsystem->RemoveLabelReader(this);
    }
}

void ULiDARSensor::FollowLabelSwitch()
{
    USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!bIsInitialized || !Subsystem) { return; }
    if (LabelConfig.bEnableSemanticLabels)
    {
        // FIXME: a refused join (a data asset of its own that is not the world's, or the world's class list named and
        // not loaded) is logged by the world and told to no caller: configure_sensor, which reaches here after it applied
        // the config, still replies success, and the world's Error says the sensor is not initialized, while on this
        // route it stays initialized: no label reader, its points class 0 (CastRays' Warning names the cause and cure).
        // Test: RealisticSensors.Labels.Readers.LidarSwitchedOnUnderAListThatDoesNotLoadSaysWhy.
        FString Refusal;   // logged by the world
        const bool bJoined = Subsystem->AddLabelReader(this, ERsLabelReaderUse::Lidar, LabelConfig.PaletteAsset, FString(), Refusal);
        // A refusal is latched with the asset it refused, so a capture does not ask again while that asset stays (one
        // Error per refusal; ProcessCapture asks again once the asset changed, and a new recording session asks again),
        // and the next capture that casts rays says what its points then carry in one Warning (CastRays).
        if (!bJoined) { bWarnedLabelsNoReader = false; }
        bLabelJoinRefused = !bJoined;
        bLabelJoinRefusedForWorldList = !bJoined && Subsystem->IsLabelPaletteMissing();
        RefusedLabelPaletteAsset = bJoined ? FObjectKey() : FObjectKey(LabelConfig.PaletteAsset.Get());
    }
    else
    {
        Subsystem->RemoveLabelReader(this);   // the last reader's leave puts every mesh's own values back
        bLabelJoinRefused = false;
        bLabelJoinRefusedForWorldList = false;
        RefusedLabelPaletteAsset = FObjectKey();
    }
}

void ULiDARSensor::SetFrameCounter(int64 NewValue)
{
    Pipeline.FlushFrameWorker();   // the frames in flight have their own numbers: they go out first
    CurrentFrameNumber = NewValue;
}

void ULiDARSensor::OnExportPathChanged()
{
    if (bIsInitialized)
    {
        Pipeline.FlushFrameWorker();   // captured for the old folder: out first, under the folder their capture recorded
    }
    Super::OnExportPathChanged();   // a new account, and sensor_config.json at the new path
}

void ULiDARSensor::OnRecordingSessionStarted()
{
    // A frame captured before the session belongs to none, or to an earlier one: out now, before the account and the
    // once-per-session Warnings start again.
    Pipeline.FlushFrameWorker();
    Super::OnRecordingSessionStarted();

    // A refused label join is asked again once per session (its Error and its Warning then once per session, as the
    // sensor's other once-per-session Warnings): a fix made between two recordings takes effect at the next one's first
    // capture, whatever was written in between (RS ADR-0051).
    // Test: RealisticSensors.Labels.Readers.LidarFollowsAPlainWriteOfItsSwitchAtTheNextCapture.
    bLabelJoinRefused = false;
    bLabelJoinRefusedForWorldList = false;
    bWarnedLabelsNoReader = false;
    RefusedLabelPaletteAsset = FObjectKey();

    // A session's files depend on nothing an earlier session did (the header's REPEATABILITY):
    // the scan starts again, and with it the noise stream and the instance ids.
    ResetScanState();
}

void ULiDARSensor::OnRecordingSessionEnded()
{
    if (!bIsInitialized)
    {
        return;
    }
    // Nothing captures for the session again: everything in the frame worker goes out, with room made in the export queue
    // before each frame.
    Pipeline.FlushFrameWorker(/*bRoomPerFrame*/ true);
    Pipeline.LogSessionEnd();
    Super::OnRecordingSessionEnded();   // the final session_stats: after the flush, which they count
}

void ULiDARSensor::ResetSessionStats()
{
    Super::ResetSessionStats();
    Pipeline.ResetSession();
}

TSharedRef<FJsonObject> ULiDARSensor::SessionStatsToJson() const
{
    // The base's object, so its seven keys keep their names, their order and their meaning, with the values the pipeline
    // counted:
    // - frames_exported: the base counts captures that returned true, and a capture whose frame the backlog policy
    //   dropped, or that was refused, returns true.
    // - the export queue's: every file of a frame is submitted at its delivery, and the pipeline opens its own export
    //   account there, inside the base's (the innermost counts). The base's own is added, so a file submitted
    //   under it is never left out.
    // Setting a key that is there keeps its place.
    TSharedRef<FJsonObject> Root = Super::SessionStatsToJson();
    const FReadbackRendezvous& Rendezvous = Pipeline.GetRendezvous();
    const FReadbackRendezvous::FStats& Stats = Rendezvous.GetStats();
    auto Int = [](int64 V) { return MakeShared<FJsonValueNumber>(static_cast<double>(V)); };
    Root->SetField(TEXT("frames_exported"), Int(Stats.FramesExported));
    Root->SetField(TEXT("frames_unaccounted"), Int(Rendezvous.FramesUnaccounted()));
    Root->SetField(TEXT("files_skipped"), Int(SessionExports.FilesSkipped + Stats.Exports.FilesSkipped));
    Root->SetField(TEXT("export_waits"), Int(SessionExports.Waits + Stats.Exports.Waits));
    Root->SetNumberField(TEXT("export_wait_ms"), SessionExports.WaitMs + Stats.Exports.WaitMs);
    // The frame worker's three, as every sensor on the pipeline writes them (FSensorFramePipeline::SessionStatsToJson).
    const FSensorFrameWorkerWaitStats Waits = Pipeline.GetFrameWorkerWaitStats();
    Root->SetNumberField(TEXT("frame_worker_waits"), static_cast<double>(Waits.Waits));
    Root->SetNumberField(TEXT("frame_worker_wait_ms"), Waits.WaitSeconds * 1000.0);
    Root->SetNumberField(TEXT("frames_dropped_by_policy"), static_cast<double>(Stats.FramesDroppedByPolicy));
    return Root;
}

void ULiDARSensor::ResetScanState()
{
    RotationAngle = 0.0f;
    FrameStartAngle = 0.0f;
    CurrentRotationAngle = 0.0f;
    NonRepPhase = 0.0f;
    SweepAccumTime = 0.0f;
    CurrentSweepID = 0;
    SweepPointCount = 0;
    bSweepComplete = false;
    LastSliceSeconds = 0.0f;

    // The session's first capture has no interval (ADR-0034): its zero-point frame is the
    // declared warm-up (ComputeWarmup) and is silent; any later one is said once in THIS session,
    // and so is the slice cap.
    bSessionHasFrame = false;
    bWarnedZeroPoints = false;
    bWarnedSliceCap = false;
    bWarnedLabelSaturated = false;

    SessionInstanceIds.Reset();
    NextSessionInstanceId = 1;

    // The noise of a ray is a function of (NoiseConfig.NoiseSeed, this index, the ray's index):
    // counting the session's frames from 0 again is what restarts the noise (RayNoise01).
    SessionFrameIndex = 0;
}

uint32 ULiDARSensor::SessionInstanceId(const UPrimitiveComponent* Component)
{
    if (!Component)
    {
        return 0;
    }
    uint32& Id = SessionInstanceIds.FindOrAdd(FObjectKey(Component), 0);
    if (Id == 0)
    {
        Id = NextSessionInstanceId++;
    }
    return Id;
}

void ULiDARSensor::WarnZeroPointFrame(int64 FrameNumber, const FString& Why)
{
    if (bWarnedZeroPoints)
    {
        return;
    }
    bWarnedZeroPoints = true;
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("LiDARSensor '%s': frame %lld has no points: %s. The frame is written, empty. "
             "Further zero-point frames of this session are silent."),
        *GetSensorName(), FrameNumber, *Why);
}

// ============================================================================
// ProcessCapture
// ============================================================================

float ULiDARSensor::GetMaxSliceSeconds() const
{
    return ScanConfig.ScanMode == EScanMode::Rotating
        ? 1.0f / FMath::Max(ScanConfig.RotationFrequency, KINDA_SMALL_NUMBER)
        : ScanConfig.IntegrationPeriod;
}

bool ULiDARSensor::ProcessCapture(const FSensorTimingInfo& TimingInfo)
{
    check(IsInGameThread());

    // What the frame worker finished since the last capture goes out first, in frame order; then this capture is counted.
    // No queue to make room in (GatherReadbackSlots): MakeRoomForCapture only begins the tick.
    Pipeline.CollectFinishedFrames();
    Pipeline.MakeRoomForCapture(TimingInfo);

    // Then the labels switch, before the traces: a write that reached no code of RS (a Blueprint set, C++, a sequencer
    // track) takes effect here. Every capture route (Manual, every frame, fixed step; a world's or a controller's
    // session, or a caller's own PerformCapture) reaches the sensor's capture only through USensorBase::PerformCapture,
    // which calls this. Switched on, the sensor joins the world's label readers, so the world labels the scene before
    // this capture reads a class; switched off, it leaves (the last reader's leave restores every mesh). A join the world
    // refused is asked again at the first capture that finds the switch off or LabelConfig.PaletteAsset no longer the
    // asset it refused (cleared, or set to the world's), at a new recording session (OnRecordingSessionStarted), or when
    // configure_sensor of a LabelConfig key, or an editor edit of LabelConfig, calls FollowLabelSwitch.
    // Test: RealisticSensors.Labels.Readers.LidarFollowsAPlainWriteOfItsSwitchAtTheNextCapture.
    if (const USensorWorldSubsystem* Labels = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr)
    {
        if (!LabelConfig.bEnableSemanticLabels || FObjectKey(LabelConfig.PaletteAsset.Get()) != RefusedLabelPaletteAsset)
        {
            bLabelJoinRefused = false;
        }
        if (LabelConfig.bEnableSemanticLabels != Labels->IsLabelReader(this) && !(LabelConfig.bEnableSemanticLabels && bLabelJoinRefused))
        {
            FollowLabelSwitch();
        }
    }

    // ADR-0034 decision C: every ray is cast NOW — the frame is an instant (capture_start_ns ==
    // capture_end_ns). The slice it is labelled with (angles, point count, sweep progress) is the
    // rotation over the MEASURED interval since the previous capture, not a nominal step.
    // NOTE: with no interval (the capture source's first capture, or a second capture at the
    // same world time) there is no slice to label. The frame is WRITTEN all the same, with zero
    // points — the camera convention (UCameraSensorBase::ComputeWarmup): frames are always
    // written and a session's first is DECLARED as warm-up (ComputeWarmup), so every sensor of a
    // capture has frame N and a caller is not told the sensor skipped it. The scan does not
    // advance: the next frame's slice starts where the previous one ended.
    // Test: RealisticSensors.CaptureTime.LiDARZeroIntervalWritesEmptyFrame.
    // A zero-point frame is never silent unless it is that declared first frame: a later one — no
    // world time passed, or (below) an interval too short for one point — is named in one
    // Warning per session. Test: RealisticSensors.CaptureTime.LiDARZeroPointFramesAreSaid.
    // A slice never exceeds one revolution / integration period: a long gap (skipped steps, a
    // Manual capture after a pause) would otherwise label 20 revolutions and cast 20x the rays.
    // Test: RealisticSensors.CaptureTime.LiDARSliceCap.
    // This capture's place in the session, 0-based: with the ray's own index, what its noise is
    // drawn from (RayNoise01). Every capture counts, the zero-point ones too.
    const int64 FrameIndex = SessionFrameIndex++;

    const float Interval = static_cast<float>(TimingInfo.GetIntervalSeconds());
    if (Interval <= 0.0f)
    {
        if (bSessionHasFrame)
        {
            WarnZeroPointFrame(TimingInfo.FrameNumber, TEXT("no world time passed since the previous capture"));
        }
        bSessionHasFrame = true;
        FramePoints.Reset();
        LastPointCount = 0;
        LastSliceSeconds = 0.0f;
        LastCaptureTransform = GetComponentTransform();
        FrameStartAngle = RotationAngle;   // a zero slice at the scan's current angle
        bSweepComplete = false;
        HandOverFrame(TimingInfo);
        return true;
    }
    const float MaxSlice = GetMaxSliceSeconds();
    if (Interval > MaxSlice && !bWarnedSliceCap)
    {
        bWarnedSliceCap = true;
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("LiDARSensor '%s': measured interval %.4f s exceeds one slice (%.4f s); the frame labels "
                 "one slice. Further caps of this session are silent."), *GetSensorName(), Interval, MaxSlice);
    }
    const float DeltaTime = FMath::Min(Interval, MaxSlice);
    LastSliceSeconds = DeltaTime;

    UWorld* World = GetWorld();
    if (!World)
    {
        return false;
    }

    // Store capture transform
    FTransform SensorTransform = GetComponentTransform();
    LastCaptureTransform = SensorTransform;

    // 1. Mode-specific rotation/phase update and sweep detection
    bSweepComplete = false;

    switch (ScanConfig.ScanMode)
    {
        case EScanMode::Rotating:
        {
            float DeltaAngle = ScanConfig.RotationFrequency * 360.0f * DeltaTime;
            FrameStartAngle = RotationAngle;
            float FrameEndAngle = RotationAngle + DeltaAngle;

            // Sweep completes when we cross a 360 boundary
            if (FMath::FloorToInt(FrameEndAngle / 360.0f) > FMath::FloorToInt(FrameStartAngle / 360.0f))
            {
                bSweepComplete = true;
            }

            RotationAngle = FMath::Fmod(FrameEndAngle, 360.0f);
            CurrentRotationAngle = RotationAngle;
            break;
        }
        case EScanMode::SolidState:
        {
            // Every frame is a complete sweep
            bSweepComplete = true;
            break;
        }
        case EScanMode::NonRepetitive:
        {
            SweepAccumTime += DeltaTime;
            if (SweepAccumTime >= ScanConfig.IntegrationPeriod)
            {
                bSweepComplete = true;
            }
            break;
        }
    }

    // 2. Compute beam directions
    // NOTE: an interval too short for one point (it rounds to zero at PointsPerSecond) still
    // writes its frame, with zero points: frames are always written, and the scan state above has
    // already advanced over this slice — returning here dropped the frame and kept the advance.
    bSessionHasFrame = true;
    int32 PointsThisFrame = ScanConfig.GetPointsPerFrame(DeltaTime);
    if (PointsThisFrame <= 0)
    {
        WarnZeroPointFrame(TimingInfo.FrameNumber, FString::Printf(
            TEXT("the interval since the previous capture (%.6f s) is too short for one point at %d points/s"),
            DeltaTime, ScanConfig.PointsPerSecond));
        FramePoints.Reset();
    }
    else
    {
        TArray<FVector> Directions;
        TArray<uint16> ChannelIDs;
        ComputeBeamDirections(PointsThisFrame, Directions, ChannelIDs);

        // 3. Raycast, and 4. each hit's noise (per ray: ApplyRayNoise)
        CastRays(Directions, ChannelIDs, SensorTransform, FrameIndex);
    }

    LastPointCount = FramePoints.Num();
    SweepPointCount += LastPointCount;

    // 4b. Scan preview (accumulates into ring buffer, pushes to Niagara)
    if (bShowScanPreview)
    {
        UpdateScanPreview(SensorTransform);
    }

    // 5. Debug visualization
    if (bDrawDebugPoints)
    {
        DrawDebugPoints(SensorTransform);
    }

    // 6. Hand the frame over (must happen before sweep finalization: the copy its metadata is made of holds this
    //    frame's sweep_id and accumulated time)
    HandOverFrame(TimingInfo);

    // 7. Finalize sweep
    if (bSweepComplete)
    {
        CurrentSweepID++;
        SweepPointCount = 0;

        if (ScanConfig.ScanMode == EScanMode::NonRepetitive)
        {
            SweepAccumTime = 0.0f;
        }
    }

    // The scan was made: true whether the frame was handed over, dropped by the session's backlog policy or refused
    // (HandOverFrame counts each), so OnCaptureComplete fires for every one.
    return true;
}

void ULiDARSensor::HandOverFrame(const FSensorTimingInfo& TimingInfo)
{
    const int64 Frame = TimingInfo.FrameNumber;
    Pipeline.RecordFrame(Frame);

    // Everything the frame's files and metadata are made of, now: they are built and emitted while later captures run.
    // Tests: RealisticSensors.LiDAR.OnWorker.SettingsChangedInFlightDoNotReachTheFrame, .MetadataSweepIsTheCaptures.
    FLiDARFrameInput Input;
    Input.Timing = TimingInfo;
    Input.Points = MoveTemp(FramePoints);   // so each capture's scan allocates its array anew
    Input.Outputs = Outputs;
    FLiDARFrameDescription& Description = Input.Description;
    Description.CaptureTransform = LastCaptureTransform;
    Description.PointCount = LastPointCount;
    Description.SweepID = CurrentSweepID;
    Description.bSweepComplete = bSweepComplete;
    Description.ScanMode = ScanConfig.ScanMode;
    Description.Channels = ScanConfig.Channels;
    Description.MaxRangeCm = ScanConfig.MaxRange;
    Description.RotationFrequency = ScanConfig.RotationFrequency;
    Description.IntegrationPeriod = ScanConfig.IntegrationPeriod;
    Description.StartAngle = FrameStartAngle;
    Description.SliceSeconds = LastSliceSeconds;
    Description.IntegrationElapsed = SweepAccumTime;

    // The session's "drop" policy (RS ADR-0049 decision 6): with no room in the frame worker once its finished frames
    // are delivered, the WHOLE frame is dropped, its number not reused.
    // NOTE: decided here, AFTER the rays, and not at the capture's start: the rotation, the sweep, the index the noise is
    // drawn from and the session's instance ids (given in first-hit order) have advanced as if this frame had been
    // written, so every frame that IS written equals the one a session without a drop writes. A drop decided before
    // the rays would save their time, and could change the instance ids of the frames after it.
    // A synchronous capture is never dropped. Tests: RealisticSensors.LiDAR.OnWorker.DropLeavesTheOtherFramesAsTheyWere,
    // .SynchronousIsNeverDropped.
    if (Pipeline.GetBacklogPolicy() == ESensorBacklogPolicy::Drop && !TimingInfo.bSynchronous && !Pipeline.MakeFrameWorkerRoom(1))
    {
        UE_LOG(LogRealisticSensors, Verbose,
            TEXT("LiDARSensor '%s': frame %lld dropped whole by the session's backlog policy \"drop\" (the frame worker is full)"),
            *GetSensorName(), Frame);
        Pipeline.ReleaseFrame(Frame);
        Pipeline.GetRendezvous().NoteDroppedByPolicy(1);
        return;
    }

    // A frame with no capture-time copy (an Error), or one the worker refused, is not counted as exported: it shows as
    // frames_unaccounted. Test: RealisticSensors.LiDAR.OnWorker.AccountAddsUp.
    FSensorFrameSettings Settings;
    if (Pipeline.TakeFrameSettings(Frame, Settings, /*bKeepSettings*/ false) &&
        Pipeline.SubmitFrameCompute(Frame, MoveTemp(Settings), MakeFrameCompute(MoveTemp(Input))))
    {
        Pipeline.GetRendezvous().NoteExportedWithoutQueues(1, /*bAtSessionEnd*/ false);
    }
    if (TimingInfo.bSynchronous)
    {
        Pipeline.FlushFrameWorker();   // the caller asked for the frame inside the call
    }
}

FSensorFrameSettings ULiDARSensor::MakeFrameSettings()
{
    return FSensorFrameSettings::FromSensor(*this);
}

bool ULiDARSensor::GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute)
{
    UE_LOG(LogRealisticSensors, Error,
        TEXT("LiDARSensor '%s': asked to gather frame %lld, but no readback queue holds a LiDAR frame"),
        *GetSensorName(), Frame.Frame);
    return false;
}

// ============================================================================
// Beam Direction Computation
// ============================================================================

void ULiDARSensor::ComputeBeamDirections(
    int32 PointsThisFrame,
    TArray<FVector>& OutDirections,
    TArray<uint16>& OutChannelIDs)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_LiDAR_BeamDirections);
    switch (ScanConfig.ScanMode)
    {
        case EScanMode::Rotating:
        {
            // FrameStartAngle and RotationAngle were set in ProcessCapture
            float FrameEndAngle = FrameStartAngle +
                ScanConfig.RotationFrequency * 360.0f *
                (static_cast<float>(PointsThisFrame) / ScanConfig.PointsPerSecond);
            ComputeBeamDirections_Rotating(FrameStartAngle, FrameEndAngle,
                PointsThisFrame, OutDirections, OutChannelIDs);
            break;
        }
        case EScanMode::SolidState:
            ComputeBeamDirections_SolidState(PointsThisFrame, OutDirections, OutChannelIDs);
            break;
        case EScanMode::NonRepetitive:
            ComputeBeamDirections_NonRepetitive(PointsThisFrame, OutDirections, OutChannelIDs);
            break;
    }
}

void ULiDARSensor::ComputeBeamDirections_Rotating(
    float StartAngle, float EndAngle, int32 PointsThisFrame,
    TArray<FVector>& OutDirections,
    TArray<uint16>& OutChannelIDs) const
{
    int32 Channels = FMath::Max(1, ScanConfig.Channels);
    int32 PointsPerChannel = FMath::Max(1, PointsThisFrame / Channels);
    int32 TotalPoints = PointsPerChannel * Channels;

    OutDirections.SetNumUninitialized(TotalPoints);
    OutChannelIDs.SetNumUninitialized(TotalPoints);

    float AngleSpan = EndAngle - StartAngle;
    float VerticalFOV = ScanConfig.GetVerticalFOV();

    for (int32 Ch = 0; Ch < Channels; ++Ch)
    {
        float VerticalAngle = (Channels > 1)
            ? ScanConfig.LowerFOV + (VerticalFOV * Ch / (Channels - 1))
            : (ScanConfig.LowerFOV + ScanConfig.UpperFOV) * 0.5f;

        float VerticalRad = FMath::DegreesToRadians(VerticalAngle);
        float CosVert = FMath::Cos(VerticalRad);
        float SinVert = FMath::Sin(VerticalRad);

        for (int32 Pt = 0; Pt < PointsPerChannel; ++Pt)
        {
            float HorizontalAngle = StartAngle + (AngleSpan * Pt / PointsPerChannel);
            float HorizontalRad = FMath::DegreesToRadians(HorizontalAngle);

            FVector Dir;
            Dir.X = CosVert * FMath::Cos(HorizontalRad);
            Dir.Y = CosVert * FMath::Sin(HorizontalRad);
            Dir.Z = SinVert;

            int32 Index = Ch * PointsPerChannel + Pt;
            OutDirections[Index] = Dir;
            OutChannelIDs[Index] = static_cast<uint16>(Ch);
        }
    }
}

void ULiDARSensor::ComputeBeamDirections_SolidState(
    int32 PointsThisFrame,
    TArray<FVector>& OutDirections,
    TArray<uint16>& OutChannelIDs) const
{
    // Distribute beams as a uniform grid across full FOV
    int32 Channels = FMath::Max(1, ScanConfig.Channels);
    int32 PointsPerChannel = FMath::Max(1, PointsThisFrame / Channels);
    int32 TotalPoints = PointsPerChannel * Channels;

    OutDirections.SetNumUninitialized(TotalPoints);
    OutChannelIDs.SetNumUninitialized(TotalPoints);

    float VerticalFOV = ScanConfig.GetVerticalFOV();
    float HalfHFOV = ScanConfig.HorizontalFOV * 0.5f;

    for (int32 Ch = 0; Ch < Channels; ++Ch)
    {
        float VerticalAngle = (Channels > 1)
            ? ScanConfig.LowerFOV + (VerticalFOV * Ch / (Channels - 1))
            : (ScanConfig.LowerFOV + ScanConfig.UpperFOV) * 0.5f;

        float VerticalRad = FMath::DegreesToRadians(VerticalAngle);
        float CosVert = FMath::Cos(VerticalRad);
        float SinVert = FMath::Sin(VerticalRad);

        for (int32 Pt = 0; Pt < PointsPerChannel; ++Pt)
        {
            // Evenly spaced across horizontal FOV, centered on forward
            float HorizontalAngle = -HalfHFOV + (ScanConfig.HorizontalFOV * Pt / FMath::Max(1, PointsPerChannel - 1));
            float HorizontalRad = FMath::DegreesToRadians(HorizontalAngle);

            FVector Dir;
            Dir.X = CosVert * FMath::Cos(HorizontalRad);
            Dir.Y = CosVert * FMath::Sin(HorizontalRad);
            Dir.Z = SinVert;

            int32 Index = Ch * PointsPerChannel + Pt;
            OutDirections[Index] = Dir;
            OutChannelIDs[Index] = static_cast<uint16>(Ch);
        }
    }
}

void ULiDARSensor::ComputeBeamDirections_NonRepetitive(
    int32 PointsThisFrame,
    TArray<FVector>& OutDirections,
    TArray<uint16>& OutChannelIDs)
{
    // Lissajous-like pattern: two incommensurate frequencies create a
    // non-repeating fill pattern across the FOV. Phase advances each frame,
    // building coverage over the integration period.
    //
    // Real Livox sensors use specific rosette parameters. This approximation
    // gives qualitatively similar progressive fill behavior.

    OutDirections.SetNumUninitialized(PointsThisFrame);
    OutChannelIDs.SetNumUninitialized(PointsThisFrame);

    float HalfHFOV = ScanConfig.HorizontalFOV * 0.5f;
    float HalfVFOV = ScanConfig.GetVerticalFOV() * 0.5f;
    float VCenter = (ScanConfig.UpperFOV + ScanConfig.LowerFOV) * 0.5f;

    // Incommensurate frequency ratio for non-repetitive coverage
    // Golden ratio ensures maximal spacing between successive samples
    const float FreqRatio = 1.6180339887f;  // phi
    const float BaseFreq = 7.0f;            // revolutions per integration period

    int32 Channels = FMath::Max(1, ScanConfig.Channels);

    for (int32 i = 0; i < PointsThisFrame; ++i)
    {
        float t = NonRepPhase + static_cast<float>(i) / ScanConfig.PointsPerSecond;

        float HAngle = HalfHFOV * FMath::Sin(2.0f * PI * BaseFreq * t);
        float VAngle = VCenter + HalfVFOV * FMath::Sin(2.0f * PI * BaseFreq * FreqRatio * t);

        float VRad = FMath::DegreesToRadians(VAngle);
        float HRad = FMath::DegreesToRadians(HAngle);

        FVector Dir;
        Dir.X = FMath::Cos(VRad) * FMath::Cos(HRad);
        Dir.Y = FMath::Cos(VRad) * FMath::Sin(HRad);
        Dir.Z = FMath::Sin(VRad);

        OutDirections[i] = Dir;
        // Assign channel based on vertical quantization
        float NormV = (VAngle - ScanConfig.LowerFOV) / FMath::Max(1.0f, ScanConfig.GetVerticalFOV());
        OutChannelIDs[i] = static_cast<uint16>(FMath::Clamp(
            FMath::RoundToInt32(NormV * (Channels - 1)), 0, Channels - 1));
    }

    // Advance phase for next frame
    NonRepPhase += static_cast<float>(PointsThisFrame) / ScanConfig.PointsPerSecond;
}

// ============================================================================
// Raycasting
// ============================================================================

void ULiDARSensor::CastRays(
    const TArray<FVector>& Directions,
    const TArray<uint16>& ChannelIDs,
    const FTransform& SensorTransform,
    int64 FrameIndex)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_LiDAR_CastRays);
    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    int32 NumRays = Directions.Num();
    FVector SensorLocation = SensorTransform.GetLocation();
    FQuat SensorRotation = SensorTransform.GetRotation();
    FQuat InvSensorRotation = SensorRotation.Inverse();

    float MaxRangeCm = ScanConfig.MaxRange;
    float MinRangeCm = ScanConfig.MinRange;
    bool bWantLabels = LabelConfig.bEnableSemanticLabels;

    FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(LiDARTrace), true);
    TraceParams.bReturnPhysicalMaterial = true;  // for future intensity models

    // NOTE: every ray writes its OWN slot, and the hits are then gathered in ray order on this
    // thread. Hits used to take the next free slot from an atomic counter inside the parallel
    // loop, so the order of the points in every output file followed thread timing: two
    // identical runs wrote different files. The traces stay parallel; only the order is fixed.
    // Test: RealisticSensors.LiDAR.Repeat.PointsAreInRayOrder.
    struct FRayResult
    {
        FLiDARPoint Point;
        const UPrimitiveComponent* Component = nullptr;   // the hit component, for its class and instance id
        bool bHit = false;
    };
    TArray<FRayResult> RayResults;
    RayResults.SetNum(NumRays);

    ParallelFor(NumRays, [&](int32 Index)
    {
        FVector WorldDir = SensorRotation.RotateVector(Directions[Index]);
        FVector TraceEnd = SensorLocation + WorldDir * MaxRangeCm;

        FHitResult Hit;
        bool bHit = World->LineTraceSingleByChannel(
            Hit,
            SensorLocation,
            TraceEnd,
            ECC_Visibility,
            TraceParams);

        if (bHit && Hit.Distance >= MinRangeCm)
        {
            // Hit point in sensor-local coordinates
            FVector HitLocal = InvSensorRotation.RotateVector(Hit.ImpactPoint - SensorLocation);

            // Incidence angle: angle between incoming beam and surface normal
            // WorldDir points away from sensor; normal points away from surface
            // cos(theta) = dot(-beam, normal) = dot(normal, -WorldDir)
            float CosAngle = FMath::Abs(FVector::DotProduct(Hit.ImpactNormal, -WorldDir));
            float IncAngle = FMath::Acos(FMath::Clamp(CosAngle, 0.0f, 1.0f));

            FRayResult& Result = RayResults[Index];
            Result.bHit = true;
            Result.Component = bWantLabels ? Hit.GetComponent() : nullptr;

            FLiDARPoint& Point = Result.Point;
            Point.Position = HitLocal;
            Point.Normal = Hit.ImpactNormal;
            Point.Range = Hit.Distance;
            Point.IncidenceAngle = IncAngle;
            Point.Intensity = ComputeIntensity(Hit.Distance, CosAngle);
            Point.ChannelID = ChannelIDs[Index];
        }
    });

    // The hits, in ray order. The instance id is given here, on this thread and in this order:
    // a per-session id in first-hit order (SessionInstanceId), not the component's engine object
    // index, which differs from run to run. 0 with labels off.
    // Test: RealisticSensors.LiDAR.Repeat.InstanceIdsArePerSession.
    // The class is the hit mesh's record in the world's labels (RS ADR-0051), never the stencil the
    // mesh shows: that may be thermal's private number. A
    // hit on a component with no record, or a record of class 0, is class 0. A run of rays on one
    // component asks once.
    // NOTE: no frozen copy of the labels is needed: the traces and this read are one blocking call
    // on the game thread, and the world changes labels only on the game thread, so the labels read
    // here are the ones the frame traced.
    // Test: RealisticSensors.Labels.Readers.LidarReadsClassOfAPrivateNumber.
    // The noise model then judges each hit on its own (ApplyRayNoise). A hit it drops has still
    // taken its instance id above, so the ids do not depend on the noise settings.
    const USensorWorldSubsystem* Labels = bWantLabels ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    // A LiDAR with labels on is a label reader at every capture (ProcessCapture follows the switch first), unless the
    // world refused its join: then it says so once per refusal (a refusal is asked again at most once per session while
    // nothing is changed, ProcessCapture).
    // Its words follow the refusal's cause: a capture asks again when the sensor's own asset changes, never when the
    // world's list comes to load, so the cure differs. Test: RealisticSensors.Labels.Readers.
    // LidarSwitchedOnUnderAListThatDoesNotLoadSaysWhy (the world's list), .LidarFollowsAPlainWriteOfItsSwitchAtTheNextCapture
    // (its own asset).
    if (Labels && bLabelJoinRefused && !bWarnedLabelsNoReader && bLabelJoinRefusedForWorldList)
    {
        bWarnedLabelsNoReader = true;
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("LiDARSensor '%s': semantic labels are on but its join of the world's label readers was refused: the "
                 "world's class list (LabelPalette '%s') does not load (the world's Error above), so it is no label "
                 "reader and its points carry class 0. Set a class list that loads (LabelPalette, or SetLabelDefinition), "
                 "then start a new recording session or write a LabelConfig key with configure_sensor: the sensor asks "
                 "again then. Its next capture alone does not ask."),
            *GetSensorName(), *Labels->LabelPalette.ToString());
    }
    else if (Labels && bLabelJoinRefused && !bWarnedLabelsNoReader)
    {
        bWarnedLabelsNoReader = true;
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("LiDARSensor '%s': semantic labels are on but its join of the world's label readers was refused (the "
                 "world's Error above: a data asset of its own that is not the world's), so it is no label reader: its "
                 "points read the world's labels as any LiDAR's do, so they carry a class only while another sensor that "
                 "reads labels keeps the world labelled, and class 0 otherwise. Clear LabelConfig.PaletteAsset (empty "
                 "means the world's) or set it to the world's asset: the next capture asks again. A new recording "
                 "session asks again too."), *GetSensorName());
    }
    const UPrimitiveComponent* ClassComponent = nullptr;
    uint8 ComponentClass = 0;
    const bool bNoise = NoiseConfig.HasNoise();
    FramePoints.Reset();
    for (int32 RayIndex = 0; RayIndex < NumRays; ++RayIndex)
    {
        FRayResult& Result = RayResults[RayIndex];
        if (Result.bHit)
        {
            if (Labels && Result.Component != ClassComponent)
            {
                ClassComponent = Result.Component;
                ComponentClass = Labels->ClassOfMesh(Cast<UMeshComponent>(Result.Component));
            }
            Result.Point.ClassID = Labels ? ComponentClass : 0;
            Result.Point.InstanceID = SessionInstanceId(Result.Component);
            if (!bNoise || ApplyRayNoise(Result.Point, FrameIndex, RayIndex))
            {
                FramePoints.Add(Result.Point);
            }
        }
    }
}

// ============================================================================
// Intensity
// ============================================================================

float ULiDARSensor::ComputeIntensity(float DistanceCm, float CosIncidenceAngle) const
{
    float DistanceM = DistanceCm / 100.0f;

    // Lambertian reflectance: intensity proportional to cos(incidence angle)
    float Reflectance = 0.5f;  // TODO: read from PhysicalMaterial in future
    float Lambertian = Reflectance * FMath::Max(CosIncidenceAngle, 0.0f);

    float Attenuation = FMath::Exp(-2.0f * NoiseConfig.AtmosphereAttenuationRate * DistanceM);
    float Intensity = Lambertian * Attenuation;

    return FMath::Clamp(Intensity, 0.0f, 1.0f);
}

// ============================================================================
// Noise
// ============================================================================

float ULiDARSensor::RayNoise01(int32 Seed, int64 FrameIndex, int32 RayIndex, uint32 Draw)
{
    // A counter-based generator: no state, so a draw depends on its four coordinates and on
    // nothing drawn before it. Ref: SplitMix64's output function (Steele, Lea & Flood 2014,
    // "Fast Splittable Pseudorandom Number Generators"), applied once per coordinate.
    auto Mix = [](uint64 Z)
    {
        Z += 0x9E3779B97F4A7C15ull;
        Z = (Z ^ (Z >> 30)) * 0xBF58476D1CE4E5B9ull;
        Z = (Z ^ (Z >> 27)) * 0x94D049BB133111EBull;
        return Z ^ (Z >> 31);
    };
    uint64 Z = Mix(static_cast<uint64>(static_cast<uint32>(Seed)));
    Z = Mix(Z ^ static_cast<uint64>(FrameIndex));
    Z = Mix(Z ^ static_cast<uint64>(static_cast<uint32>(RayIndex)));
    Z = Mix(Z ^ static_cast<uint64>(Draw));
    return static_cast<float>(Z >> 40) * (1.0f / 16777216.0f);   // the top 24 bits: [0, 1)
}

bool ULiDARSensor::ApplyRayNoise(FLiDARPoint& Point, int64 FrameIndex, int32 RayIndex) const
{
    // NOTE: PER RAY. Every draw comes from (NoiseSeed, session frame index, ray index, which
    // draw), never from a stream the other rays share: one stream consumed hit by hit made the
    // noise of every later point of the session depend on whether an earlier ray hit — one
    // collider more or less, and every noisy value after it moved. A ray's four draws are
    // fixed slots, used or not, so switching one option on does not move another's values.
    // Tests: RealisticSensors.LiDAR.Repeat.NoiseIsPerRay, .NoiseFollowsTheSeed.
    enum : uint32 { DrawDrop = 0, DrawIntensityDrop = 1, DrawRangeA = 2, DrawRangeB = 3 };
    auto Draw = [this, FrameIndex, RayIndex](uint32 Which)
    {
        return RayNoise01(NoiseConfig.NoiseSeed, FrameIndex, RayIndex, Which);
    };

    // General ray drop
    if (NoiseConfig.DropOffRate > 0.0f && Draw(DrawDrop) < NoiseConfig.DropOffRate)
    {
        return false;
    }
    // Intensity-based ray drop: below the limit the drop probability rises linearly, from 0 at
    // the limit to 1 at zero intensity.
    // Test: RealisticSensors.LiDAR.Repeat.IntensityDropOffAloneDrops.
    if (NoiseConfig.DropOffIntensityLimit > 0.0f && Point.Intensity < NoiseConfig.DropOffIntensityLimit)
    {
        const float DropProb = 1.0f - (Point.Intensity / NoiseConfig.DropOffIntensityLimit);
        if (Draw(DrawIntensityDrop) < DropProb)
        {
            return false;
        }
    }

    // Range noise: Gaussian, RangeNoiseSigma its standard deviation (it was uniform in
    // +-RangeNoiseSigma, a standard deviation of 0.58 sigma). Ref: Box & Muller 1958.
    // Test: RealisticSensors.LiDAR.Repeat.RangeNoiseIsGaussian.
    if (NoiseConfig.RangeNoiseSigma > 0.0f)
    {
        const float U1 = FMath::Max(Draw(DrawRangeA), 1e-7f);
        const float U2 = Draw(DrawRangeB);
        const float Normal = FMath::Sqrt(-2.0f * FMath::Loge(U1)) * FMath::Cos(2.0f * PI * U2);
        const float NoisedRange = Point.Range + Normal * NoiseConfig.RangeNoiseSigma;
        if (NoisedRange <= 0.0f)
        {
            return false;
        }
        // Recompute position from noised range (same direction)
        const FVector Dir = Point.Position.GetSafeNormal();
        Point.Position = Dir * NoisedRange;
        Point.Range = NoisedRange;
    }
    return true;
}

// ============================================================================
// Debug Visualization
// ============================================================================

void ULiDARSensor::DrawDebugPoints(const FTransform& SensorTransform)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_LiDAR_DebugPoints);
    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    FVector SensorLocation = SensorTransform.GetLocation();
    FQuat SensorRotation = SensorTransform.GetRotation();

    int32 DrawCount = FramePoints.Num();
    if (DebugMaxDrawPoints > 0 && DrawCount > DebugMaxDrawPoints)
    {
        DrawCount = DebugMaxDrawPoints;
    }

    // Duration: slightly more than one frame so points don't flicker
    float Duration = -1.0f;  // single frame

    for (int32 i = 0; i < DrawCount; ++i)
    {
        const FLiDARPoint& Pt = FramePoints[i];

        // Reconstruct world-space position
        FVector WorldPos = SensorLocation + SensorRotation.RotateVector(Pt.Position);

        // Color by intensity: red (low) -> yellow -> green (high)
        FColor Color = FColor::MakeRedToGreenColorFromScalar(Pt.Intensity);

        // Override color for labeled points (non-zero class)
        if (Pt.ClassID > 0)
        {
            // Distinct hue per class using simple hash
            uint8 Hue = static_cast<uint8>(Pt.ClassID * 37);
            Color = FLinearColor::MakeFromHSV8(Hue, 200, 255).ToFColor(true);
        }

        DrawDebugPoint(World, WorldPos, DebugPointSize, Color, false, Duration);

        if (bDrawDebugLines)
        {
            DrawDebugLine(World, SensorLocation, WorldPos,
                FColor(Color.R / 3, Color.G / 3, Color.B / 3, 80),  // dimmer line
                false, Duration);
        }
    }
}

// ============================================================================
// Scan Preview (Niagara)
// ============================================================================

void ULiDARSensor::UpdateScanPreview(const FTransform& SensorTransform)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_LiDAR_ScanPreview);
    if (!PreviewNiagaraComponent)
    {
        return;
    }

    FVector SensorLocation = SensorTransform.GetLocation();
    FQuat SensorRotation = SensorTransform.GetRotation();

    // Append frame points to ring buffer
    for (const FLiDARPoint& Pt : FramePoints)
    {
        FVector WorldPos = SensorLocation + SensorRotation.RotateVector(Pt.Position);

        PreviewPositions[PreviewWriteIndex] = WorldPos;

        // Compute color for non-Age modes (Age recolors all points below)
        if (PreviewColorMode == EPreviewColorMode::Intensity)
        {
            PreviewColors[PreviewWriteIndex] = FLinearColor(FColor::MakeRedToGreenColorFromScalar(Pt.Intensity));
        }
        else if (PreviewColorMode == EPreviewColorMode::SemanticClass)
        {
            PreviewColors[PreviewWriteIndex] = (Pt.ClassID > 0)
                ? FLinearColor::MakeFromHSV8(static_cast<uint8>(Pt.ClassID * 37), 200, 255)
                : FLinearColor(0.5f, 0.5f, 0.5f);
        }
        else if (PreviewColorMode == EPreviewColorMode::Height)
        {
            float RelZ = WorldPos.Z - SensorLocation.Z;
            float NormZ = FMath::Clamp(RelZ / ScanConfig.MaxRange + 0.5f, 0.0f, 1.0f);
            PreviewColors[PreviewWriteIndex] = FLinearColor::LerpUsingHSV(
                FLinearColor::Blue, FLinearColor::Red, NormZ);
        }

        PreviewWriteIndex = (PreviewWriteIndex + 1) % PreviewMaxPoints;
        PreviewPointCount = FMath::Min(PreviewPointCount + 1, PreviewMaxPoints);
    }

    // Age mode: recompute all colors based on position in ring buffer
    if (PreviewColorMode == EPreviewColorMode::Age && PreviewPointCount > 1)
    {
        float InvMax = 1.0f / static_cast<float>(PreviewPointCount - 1);
        for (int32 i = 0; i < PreviewPointCount; ++i)
        {
            int32 Age = (PreviewWriteIndex - 1 - i + PreviewMaxPoints) % PreviewMaxPoints;
            float NormAge = static_cast<float>(Age) * InvMax;
            PreviewColors[i] = FLinearColor::LerpUsingHSV(
                FLinearColor::Green, FLinearColor::Red, NormAge);
        }
    }
    
    // Push to Niagara
    PreviewNiagaraComponent->SetVariableInt(FName(TEXT("PointCount")), PreviewPointCount);
    PreviewNiagaraComponent->SetVariableFloat(FName(TEXT("PointSize")), PreviewPointSize);
    UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayPosition(PreviewNiagaraComponent, FName(TEXT("Positions")), PreviewPositions);
    UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayColor(PreviewNiagaraComponent, FName(TEXT("Colors")), PreviewColors);
}

// ============================================================================
// Computing (frame worker)
// ============================================================================

// Each makes one output's contents from the frame's own points: no UObject, no member of the sensor.
namespace LiDARFrameFiles
{
    // CSV: full-fidelity export with all per-point fields
    FString MakeCsv(const TArray<FLiDARPoint>& Points)
    {
        FString Content = TEXT("x,y,z,nx,ny,nz,intensity,incidence_angle,class_id,instance_id,channel_id,r,g,b,a\n");
        for (const FLiDARPoint& Pt : Points)
        {
            Content += FString::Printf(TEXT("%.6f,%.6f,%.6f,%.4f,%.4f,%.4f,%.4f,%.4f,%d,%u,%d,%d,%d,%d,%d\n"),
                Pt.Position.X / 100.0f,
                -Pt.Position.Y / 100.0f,
                Pt.Position.Z / 100.0f,
                Pt.Normal.X,
                -Pt.Normal.Y,
                Pt.Normal.Z,
                Pt.Intensity,
                Pt.IncidenceAngle,
                Pt.ClassID,
                Pt.InstanceID,
                Pt.ChannelID,
                Pt.Color.R, Pt.Color.G, Pt.Color.B, Pt.Color.A);
        }
        return Content;
    }

    // SemanticKITTI .label: uint32 per point (lower 16 = semantic, upper 16 = instance)
    TArray<uint8> MakeLabels(const TArray<FLiDARPoint>& Points, bool& bOutSaturated)
    {
        const int32 NumPoints = Points.Num();

        TArray<uint8> BinaryData;
        BinaryData.SetNumUninitialized(NumPoints * sizeof(uint32));
        uint32* LabelPtr = reinterpret_cast<uint32*>(BinaryData.GetData());

        // NOTE: the format's instance field is 16 bits and the session's ids are not: an id above
        // 65535 is written as 65535 (saturated), never wrapped — masking the low 16 bits turned id
        // 65536 into 0, which is "no instance", and 65537 into another component's id 1. Said once
        // per session, when the frame is delivered (OnFrameDelivered); the CSV carries every id whole.
        // Test: RealisticSensors.LiDAR.Repeat.LabelInstanceIdsSaturate.
        for (int32 i = 0; i < NumPoints; ++i)
        {
            // SemanticKITTI format: lower 16 bits = semantic ID, upper 16 bits = instance ID
            uint16 Semantic = static_cast<uint16>(Points[i].ClassID);
            bOutSaturated |= Points[i].InstanceID > MAX_uint16;
            uint16 Instance = static_cast<uint16>(FMath::Min<uint32>(Points[i].InstanceID, MAX_uint16));
            LabelPtr[i] = static_cast<uint32>(Semantic) | (static_cast<uint32>(Instance) << 16);
        }
        return BinaryData;
    }
}

// KITTI binary: N * (x,y,z,intensity) as float32, meters, right-handed
TArray<uint8> ULiDARSensor::EncodeKittiBin(const TArray<FLiDARPoint>& Points)
{
    int32 NumPoints = Points.Num();

    TArray<uint8> BinaryData;
    BinaryData.SetNumUninitialized(NumPoints * 4 * sizeof(float));
    float* FloatPtr = reinterpret_cast<float*>(BinaryData.GetData());

    for (int32 i = 0; i < NumPoints; ++i)
    {
        const FLiDARPoint& Pt = Points[i];
        // Unreal -> KITTI: X=forward, Y=-right, Z=up, cm->meters
        FloatPtr[i * 4 + 0] =  Pt.Position.X / 100.0f;
        FloatPtr[i * 4 + 1] = -Pt.Position.Y / 100.0f;
        FloatPtr[i * 4 + 2] =  Pt.Position.Z / 100.0f;
        FloatPtr[i * 4 + 3] =  Pt.Intensity;
    }

    return BinaryData;
}

// Each output is ONE data record per frame (RS ADR-0040 step 4), tagged with what its bytes are, and emitted by the
// pipeline's delivery through the function every sensor's data files go through (FSensorOutput::EmitFrameData): the
// sinks resolved for this sensor at the capture take it, and the "files" sink writes the file. Nothing here writes one.
// Test: RealisticSensors.Sink.RecordsFromLiDARFrame.
FSensorFrameOutput ULiDARSensor::ComputeFrame(FLiDARFrameInput&& Input)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_LiDAR_ComputeFrame);
    FSensorFrameOutput Output;
    Output.Timing = Input.Timing;
    TSharedRef<FLiDARFrameResult, ESPMode::ThreadSafe> Result = MakeShared<FLiDARFrameResult, ESPMode::ThreadSafe>();
    Result->Description = Input.Description;

    // NOTE: a frame with zero points (no interval, or no ray returned) is an EMPTY .bin and .label file, not a
    // missing one: the frame's metadata lists it. A record with no bytes is refused by default, so these two say that
    // no bytes IS their data (FSensorFrameRecord::bAllowEmpty). The CSV always holds its header.
    // Tests: RealisticSensors.CaptureTime.LiDARZeroIntervalWritesEmptyFrame, RealisticSensors.Sink.RecordsFromLiDARFrame.
    auto Add = [&Output](const FLiDAROutputConfig& Config, const TCHAR* Extension, FSensorPayloadRef Payload,
        ESensorDataEncoding Encoding, bool bAllowEmpty)
    {
        FSensorFrameRecord& Record = Output.Records.Emplace_GetRef(MoveTemp(Payload));
        Record.Channel = Config.Subfolder;
        Record.Extension = Extension;
        Record.DataEncoding = Encoding;
        Record.bAllowEmpty = bAllowEmpty;
    };
    for (const FLiDAROutputConfig& Config : Input.Outputs)
    {
        if (!Config.IsValid())
        {
            continue;
        }
        switch (Config.OutputType)
        {
            case ELiDAROutputType::PointCloudBin:
                Add(Config, TEXT("bin"), FSensorPayload::MakeBinary(EncodeKittiBin(Input.Points)),
                    ESensorDataEncoding::LidarPointsKittiBin, /*bAllowEmpty*/ true);
                break;
            case ELiDAROutputType::PointCloudCSV:
                Add(Config, TEXT("csv"), FSensorPayload::MakeText(LiDARFrameFiles::MakeCsv(Input.Points)),
                    ESensorDataEncoding::LidarPointsCsv, /*bAllowEmpty*/ false);
                break;
            case ELiDAROutputType::SemanticLabels:
                Add(Config, TEXT("label"),
                    FSensorPayload::MakeBinary(LiDARFrameFiles::MakeLabels(Input.Points, Result->bLabelIdsSaturated)),
                    ESensorDataEncoding::LidarLabelsSemanticKitti, /*bAllowEmpty*/ true);
                break;
        }
    }
    Output.Extension = Result;
    return Output;
}

FSensorFrameCompute ULiDARSensor::MakeFrameCompute(FLiDARFrameInput&& Input)
{
    return [Input = MoveTemp(Input)]() mutable { return ComputeFrame(MoveTemp(Input)); };
}

// ============================================================================
// Delivery (game thread: at a later capture or a flush; inside a synchronous capture)
// ============================================================================

void ULiDARSensor::DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles)
{
    DeliveringResult = static_cast<const FLiDARFrameResult*>(Output.Extension.Get());
    Pipeline.EmitFrameMetadata(Output.Timing, OutputFiles,
        [this, &Output](FSensorMetadataBuilder& Builder) { PopulateFrameMetadata(Output.Timing, Builder); });
    DeliveringResult = nullptr;
}

void ULiDARSensor::OnFrameDelivered(const FSensorFrameOutput& Output)
{
    const FLiDARFrameResult* Result = static_cast<const FLiDARFrameResult*>(Output.Extension.Get());
    checkf(Result, TEXT("ULiDARSensor: a delivered frame without its result"));
    FramesExported++;

    if (Result->bLabelIdsSaturated && !bWarnedLabelSaturated)
    {
        bWarnedLabelSaturated = true;
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("LiDARSensor '%s': frame %lld has instance ids above 65535, which the .label format's 16-bit "
                 "instance field cannot hold: they are written as 65535 (saturated) there. The CSV output "
                 "carries the full ids. Further frames of this session are silent."),
            *GetSensorName(), Output.Timing.FrameNumber);
    }
}

// ============================================================================
// Metadata
// ============================================================================

void ULiDARSensor::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Super::PopulateConfigMetadata(Builder);

    // The preset whose values are IN FORCE (the one ApplyPreset last stamped — at init), not
    // whatever SensorPreset points at now: one assigned after init is applied at the next init.
    // "None" only when no preset was applied.
    Builder.AddCustomField(TEXT("preset"), AppliedPresetName.IsEmpty() ? FString(TEXT("None")) : AppliedPresetName);

    // Scan config
    TSharedPtr<FJsonObject> ScanObj = MakeShared<FJsonObject>();
    ScanObj->SetStringField(TEXT("scan_mode"), UEnum::GetValueAsString(ScanConfig.ScanMode));
    ScanObj->SetNumberField(TEXT("channels"), ScanConfig.Channels);
    ScanObj->SetNumberField(TEXT("upper_fov_deg"), ScanConfig.UpperFOV);
    ScanObj->SetNumberField(TEXT("lower_fov_deg"), ScanConfig.LowerFOV);
    ScanObj->SetNumberField(TEXT("horizontal_fov_deg"), ScanConfig.HorizontalFOV);
    if (ScanConfig.ScanMode == EScanMode::Rotating)
    {
        ScanObj->SetNumberField(TEXT("rotation_frequency_hz"), ScanConfig.RotationFrequency);
    }
    if (ScanConfig.ScanMode == EScanMode::NonRepetitive)
    {
        ScanObj->SetNumberField(TEXT("integration_period_s"), ScanConfig.IntegrationPeriod);
    }
    ScanObj->SetNumberField(TEXT("points_per_second"), ScanConfig.PointsPerSecond);
    ScanObj->SetNumberField(TEXT("max_range_m"), ScanConfig.MaxRange / 100.0f);
    ScanObj->SetNumberField(TEXT("min_range_m"), ScanConfig.MinRange / 100.0f);
    Builder.AddCustomObject(TEXT("scan_config"), ScanObj);

    // Noise config
    TSharedPtr<FJsonObject> NoiseObj = MakeShared<FJsonObject>();
    NoiseObj->SetNumberField(TEXT("range_noise_sigma_cm"), NoiseConfig.RangeNoiseSigma);
    NoiseObj->SetNumberField(TEXT("drop_off_rate"), NoiseConfig.DropOffRate);
    NoiseObj->SetNumberField(TEXT("drop_off_intensity_limit"), NoiseConfig.DropOffIntensityLimit);
    NoiseObj->SetNumberField(TEXT("atmosphere_attenuation_rate"), NoiseConfig.AtmosphereAttenuationRate);
    NoiseObj->SetNumberField(TEXT("noise_seed"), NoiseConfig.NoiseSeed);
    Builder.AddCustomObject(TEXT("noise_config"), NoiseObj);

    // Label config
    TSharedPtr<FJsonObject> LabelObj = MakeShared<FJsonObject>();
    LabelObj->SetBoolField(TEXT("semantic_labels_enabled"), LabelConfig.bEnableSemanticLabels);
    if (LabelConfig.PaletteAsset)
    {
        LabelObj->SetStringField(TEXT("palette"), LabelConfig.PaletteAsset->PaletteName);
    }
    Builder.AddCustomObject(TEXT("label_config"), LabelObj);

    // Units and field documentation
    TSharedPtr<FJsonObject> Units = MakeShared<FJsonObject>();
    Units->SetStringField(TEXT("position"), TEXT("meters (export)"));
    Units->SetStringField(TEXT("normals"), TEXT("unit vector, world space"));
    Units->SetStringField(TEXT("intensity"), TEXT("normalized 0-1, Lambertian"));
    Units->SetStringField(TEXT("incidence_angle"), TEXT("radians [0, PI/2]"));
    Units->SetStringField(TEXT("coordinate_system"), TEXT("sensor_local_rh_xfwd (KITTI convention)"));
    Builder.AddCustomObject(TEXT("units"), Units);

    // Outputs
    TArray<TSharedPtr<FJsonValue>> OutputArray;
    for (const FLiDAROutputConfig& Config : Outputs)
    {
        TSharedPtr<FJsonObject> OutObj = MakeShared<FJsonObject>();
        OutObj->SetBoolField(TEXT("enabled"), Config.bEnabled);
        OutObj->SetStringField(TEXT("subfolder"), Config.Subfolder);
        OutObj->SetStringField(TEXT("type"), UEnum::GetValueAsString(Config.OutputType));
        OutputArray.Add(MakeShared<FJsonValueObject>(OutObj));
    }
    Builder.GetJsonObject()->SetArrayField(TEXT("outputs"), OutputArray);
}

FSensorWarmup ULiDARSensor::ComputeWarmup() const
{
    // A session's first capture has no interval (ADR-0034), so its frame has no slice and no
    // points (ProcessCapture). Frame 1 on is a slice over a measured interval.
    FSensorWarmup Warmup;
    Warmup.Frames = 1;
    return Warmup;
}

void ULiDARSensor::PopulateFrameMetadata(
    const FSensorTimingInfo& TimingInfo,
    FSensorMetadataBuilder& Builder) const
{
    // The delivered frame's own values, never the sensor's now: a later capture has moved the scan on.
    checkf(DeliveringResult, TEXT("ULiDARSensor::PopulateFrameMetadata outside a frame's delivery"));
    const FLiDARFrameDescription& Frame = DeliveringResult->Description;

    Super::PopulateFrameMetadata(TimingInfo, Builder);

    // Override pose with our stored capture-time transform for consistency
    Builder.SetPose(Frame.CaptureTransform);

    TSharedPtr<FJsonObject> LiDARObj = MakeShared<FJsonObject>();
    LiDARObj->SetNumberField(TEXT("point_count"), Frame.PointCount);
    LiDARObj->SetNumberField(TEXT("channels"), Frame.Channels);
    LiDARObj->SetNumberField(TEXT("max_range_m"), Frame.MaxRangeCm / 100.0f);

    // Sweep tracking (present for all modes)
    LiDARObj->SetNumberField(TEXT("sweep_id"), Frame.SweepID);
    LiDARObj->SetBoolField(TEXT("sweep_complete"), Frame.bSweepComplete);

    // Mode-specific fields
    switch (Frame.ScanMode)
    {
        case EScanMode::Rotating:
            LiDARObj->SetNumberField(TEXT("rotation_angle_start_deg"), Frame.StartAngle);
            LiDARObj->SetNumberField(TEXT("rotation_angle_end_deg"),
                Frame.StartAngle + Frame.RotationFrequency * 360.0f * Frame.SliceSeconds);
            LiDARObj->SetNumberField(TEXT("rotation_frequency_hz"), Frame.RotationFrequency);
            break;
        case EScanMode::NonRepetitive:
            LiDARObj->SetNumberField(TEXT("integration_elapsed_s"), Frame.IntegrationElapsed);
            LiDARObj->SetNumberField(TEXT("integration_period_s"), Frame.IntegrationPeriod);
            break;
        case EScanMode::SolidState:
            // No additional fields needed — every frame is self-contained
            break;
    }

    Builder.AddCustomObject(TEXT("lidar"), LiDARObj);
}
