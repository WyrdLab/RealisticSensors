#include "Core/SensorBase.h"
#include "Core/SensorOutput.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorExportUtils.h"
#include "Control/SensorController.h"
#include "HAL/PlatformTime.h"
#include "Engine/World.h"
#include "Core/LogCategories.h"
#include "Dom/JsonObject.h"

// ============================================================================
// Construction
// ============================================================================

USensorBase::USensorBase()
{
    // Sensors don't tick - driven externally by controllers
    PrimaryComponentTick.bCanEverTick = false;
    PrimaryComponentTick.bStartWithTickEnabled = false;
}

// ============================================================================
// UActorComponent Interface
// ============================================================================

void USensorBase::BeginPlay()
{
    Super::BeginPlay();
    FSensorInterfaceUtils::RegisterSensorWithControllers(this);
}

void USensorBase::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    FSensorInterfaceUtils::UnregisterSensorFromControllers(this);

    if (bIsInitialized)
    {
        ShutdownSensor();
    }

    CachedParentGroupComponent.Reset();

    Super::EndPlay(EndPlayReason);
}

void USensorBase::OnAttachmentChanged()
{
    Super::OnAttachmentChanged();
    bParentCacheDirty = true;
}

// ============================================================================
// Control Mode
// ============================================================================

void USensorBase::SetControlMode(ESensorControlMode NewMode)
{
    if (CommonSettings.ControlMode == NewMode)
    {
        return;
    }

    // NOTE: refused while the sensor is being recorded. Leaving a running session and coming
    // back cannot be made whole: an unregistered sensor gets no destroy / rescan dispatch,
    // so its per-session records would silently miss what happened in between.
    FString RecordedBy;
    if (FSensorInterfaceUtils::IsInRunningSession(this, RecordedBy))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("%s: '%s' cannot change control mode while %s is recording it -- stop recording/capturing first"),
            TEXT("SensorBase"), *GetSensorName(), *RecordedBy);
        return;
    }

    // Unregister from all controllers
    FSensorInterfaceUtils::UnregisterSensorFromControllers(this);

    // Update mode
    CommonSettings.ControlMode = NewMode;

    // Re-register with appropriate controllers
    if (HasBegunPlay())
    {
        FSensorInterfaceUtils::RegisterSensorWithControllers(this);
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("SensorBase: '%s' changed control mode to %s"),
        *GetSensorName(), *UEnum::GetValueAsString(NewMode));
}

USensorController* USensorBase::GetTargetController() const
{
    return FSensorInterfaceUtils::GetTargetController(CommonSettings, GetOwner());
}

// ============================================================================
// ISensorInterface - Lifecycle
// ============================================================================

void USensorBase::InitializeSensor()
{
    if (bIsInitialized)
    {
        return;
    }

    // Reset state
    CurrentFrameNumber = 0;
    CaptureStats.Reset();
    LastTimingInfo = FSensorTimingInfo();
    // The config written below opens a new account: never an ended session's final one.
    ResetSessionStats();

    bIsInitialized = true;

    // Export static configuration
    if (CommonSettings.bExportConfigMetadata)
    {
        ExportConfigMetadata();
    }

    UE_LOG(LogRealisticSensors, Log, TEXT("SensorBase: Initialized '%s'"), *GetSensorName());
}

void USensorBase::TeardownSensor()
{
    if (!bIsInitialized)
    {
        return;
    }

    // Flush pending exports
    FSensorExportUtils::FlushPendingExports(5.0f);

    bIsInitialized = false;

    UE_LOG(LogRealisticSensors, Log, TEXT("SensorBase: Shutdown '%s' after %lld frames"),
        *GetSensorName(), CurrentFrameNumber);
}

bool USensorBase::PerformCapture(const FSensorTimingInfo& TimingInfo)
{
    if (!bIsInitialized)
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("SensorBase: Cannot capture - not initialized"));
        return false;
    }

    double StartTime = FPlatformTime::Seconds();

    // Update state
    FSensorTimingInfo CaptureTimingInfo = TimingInfo;
    CaptureTimingInfo.CaptureTransform = GetComponentTransform();

    LastTimingInfo = CaptureTimingInfo;
    CurrentFrameNumber = CaptureTimingInfo.FrameNumber;

    // Subclass capture logic. Every file it submits — a LiDAR's point clouds, any subclass's
    // frame metadata — is this sensor's in the session's account (session_stats `files_skipped`,
    // the camera base's rule; RS ADR-0041). A subclass with an account of its own (the cube's
    // rendezvous) opens its scope inside this one, and the innermost counts.
    ++SessionFramesCaptured;
    bool bSuccess = false;
    {
        FScopedExportAccount ExportScope(SessionExports);
        bSuccess = ProcessCapture(CaptureTimingInfo);
    }

    if (bSuccess)
    {
        ++SessionFramesExported;
        float ProcessingTimeMs = static_cast<float>((FPlatformTime::Seconds() - StartTime) * 1000.0);
        UpdateStats(ProcessingTimeMs);

        OnCaptureComplete.Broadcast(this, CurrentFrameNumber);
    }

    return bSuccess;
}

void USensorBase::OnRecordingSessionStarted()
{
    // The account first: the config the interface's default restates is this session's opening
    // one, not the previous session's final account.
    ResetSessionStats();
    ISensorInterface::OnRecordingSessionStarted();
}

void USensorBase::OnRecordingSessionEnded()
{
    if (!bIsInitialized)
    {
        return;
    }
    bSessionStatsFinal = true;
    if (CommonSettings.bExportConfigMetadata)
    {
        ExportSessionEndConfig();
    }
}

void USensorBase::ResetSessionStats()
{
    SessionExports = FExportAccount();
    SessionFramesCaptured = 0;
    SessionFramesExported = 0;
    bSessionStatsFinal = false;
}

TSharedRef<FJsonObject> USensorBase::SessionStatsToJson() const
{
    auto Int = [](int64 V) { return MakeShared<FJsonValueNumber>(static_cast<double>(V)); };

    TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
    Root->SetBoolField(TEXT("final"), bSessionStatsFinal);
    Root->SetField(TEXT("frames_captured"), Int(SessionFramesCaptured));
    Root->SetField(TEXT("frames_exported"), Int(SessionFramesExported));
    // Captured and not handed to export: a capture whose ProcessCapture failed.
    Root->SetField(TEXT("frames_unaccounted"), Int(SessionFramesCaptured - SessionFramesExported));
    Root->SetField(TEXT("files_skipped"), Int(SessionExports.FilesSkipped));
    Root->SetField(TEXT("export_waits"), Int(SessionExports.Waits));
    Root->SetNumberField(TEXT("export_wait_ms"), SessionExports.WaitMs);
    return Root;
}

// ============================================================================
// ISensorInterface - State
// ============================================================================

FString USensorBase::GetSensorName() const
{
    return FSensorExportUtils::GetComponentExportName(this);
}

// ============================================================================
// ISensorInterface - Export Paths
// ============================================================================

FString USensorBase::GetExportBasePath() const
{
    if (!FPaths::IsRelative(CommonSettings.OutputPath))
    {
        // Absolute path assigned by controller - already includes actor/sensor name
        return CommonSettings.OutputPath;
    }
    // Relative path (default or user-set) - resolve and append sensor name
    return FPaths::Combine(
        FSensorInterfaceUtils::ResolveOutputPath(CommonSettings.OutputPath),
        GetSensorName());
}

FString USensorBase::GetExportPath(const FString& MethodName, int64 FrameNumber, const FString& Extension) const
{
    return FSensorExportUtils::BuildExportFilePath(
        GetExportBasePath(),
        MethodName,
        FrameNumber,
        Extension);
}

// ============================================================================
// ISensorInterface - Metadata
// ============================================================================

void USensorBase::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Builder.SetSensor(GetSensorName(), GetSensorType());

    Builder.AddCustomField(TEXT("control_mode"), UEnum::GetValueAsString(CommonSettings.ControlMode));
    Builder.AddCustomField(TEXT("export_sensor_config"), CommonSettings.bExportConfigMetadata);
    Builder.AddCustomField(TEXT("export_frame_metadata"), CommonSettings.bExportFrameMetadata);
    Builder.AddCustomField(TEXT("metadata_subfolder"), CommonSettings.MetadataSubfolder);
    // ADR-0034 "Coverage": every frame 0..N is written; the leading ones that are not yet data
    // are declared here. Always both keys, 0 / {} with no warm-up.
    Builder.SetWarmup(ComputeWarmup());
    // This session's account: `final` false (zeros, not the session's numbers) until the
    // session's end rewrite. Every field, always.
    Builder.AddCustomObject(TEXT("session_stats"), SessionStatsToJson());
}

FSensorWarmup USensorBase::ComputeWarmup() const
{
    return FSensorWarmup();
}

void USensorBase::PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const
{
    Builder.SetCaptureTime(TimingInfo.FrameNumber, TimingInfo.CaptureStartNs, TimingInfo.CaptureEndNs);
    Builder.SetPose(TimingInfo.CaptureTransform);
}

void USensorBase::OnExportPathChanged()
{
    // A reroute opens the next session's folder: the config written there must never restate the
    // previous session's final session_stats (UCameraSensorBase's rule).
    ResetSessionStats();

    // Re-emit sensor_config.json so it lands at the new path. Without this,
    // a takeover that reroutes a sensor to a new session folder would leave
    // its config behind in the prior folder. A later session in the SAME folder is restated by
    // OnRecordingSessionStarted.
    if (bIsInitialized && CommonSettings.bExportConfigMetadata)
    {
        ExportConfigMetadata();
    }
}

void USensorBase::ExportConfigMetadata()
{
    FSensorMetadataBuilder Builder;
    PopulateConfigMetadata(Builder);
    FSensorOutput::AddProvenance(*this, Builder);
    LastConfigBuilder = Builder;
    bHaveLastConfig = true;
    EmitConfig(Builder);
}

void USensorBase::ExportSessionEndConfig()
{
    if (!bHaveLastConfig)
    {
        ExportConfigMetadata();
        return;
    }
    // NOTE: the description as last written (the session's opening state) plus the final
    // session_stats — NOT a fresh PopulateConfigMetadata, which would restate at the session's
    // END what the config says about its frames: a property changed mid-session, or the
    // provenance of a sensor that is leaving its driver (capture_point reads "caller" by then).
    FSensorMetadataBuilder Builder = LastConfigBuilder;
    Builder.AddCustomObject(TEXT("session_stats"), SessionStatsToJson());
    EmitConfig(Builder);
}

void USensorBase::EmitConfig(const FSensorMetadataBuilder& Builder)
{
    // NOTE: synchronous. sensor_config.json is rewritten IN PLACE per lifecycle event (init,
    // reroute, session start, session end), never per frame; the event returns with the file
    // written and the Emit result says whether it landed.
    FSensorOutputRecord Record = FSensorOutput::MakeSidecarRecord(
        *this, TEXT("sensor_config"), TEXT("json"), FSensorPayload::MakeText(Builder.ToJSON(true)));
    Record.bSynchronous = true;
    // File-side reporting follows the FILE sink's own result: with "files" absent from the
    // list there is no file to report on, and another sink's refusal is not a file failure
    // (FSensorOutput counts and logs those).
    const FSensorEmitResult Result = FSensorOutput::Emit(*this, Record);
    if (Result.WasRefusedBy(FName(RS::FileSinkName)))
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("SensorBase: Failed to write %s in %s"),
            *Record.GetRelativeFilePath(), *Record.ExportBasePath);
    }
    else if (Result.WasAcceptedBy(FName(RS::FileSinkName)))
    {
        UE_LOG(LogRealisticSensors, Log, TEXT("SensorBase: Exported sensor config to %s"), *Record.ExportBasePath);
    }
}

void USensorBase::ExportFrameMetadata(const FSensorTimingInfo& TimingInfo, const TArray<FString>& OutputFiles)
{
    if (!CommonSettings.bExportFrameMetadata)
    {
        return;
    }

    FSensorMetadataBuilder Builder;
    PopulateFrameMetadata(TimingInfo, Builder);

    // Entries are relative to the export folder: each is what an emitted record's
    // GetRelativeFilePath said (a cube face, a LiDAR point file; the IMU lists none).
    for (const FString& RelativePath : OutputFiles)
    {
        Builder.AddOutputFile(RelativePath);
    }

    FSensorOutput::Emit(*this, FSensorOutput::MakeFrameRecord(
        *this, TimingInfo, CommonSettings.MetadataSubfolder, TEXT("json"),
        FSensorPayload::MakeText(Builder.ToJSON(true))));
}

// ============================================================================
// Parent Hierarchy
// ============================================================================

USceneComponent* USensorBase::GetParentGroupComponent() const
{
    if (bParentCacheDirty)
    {
        RefreshParentCache();
    }
    return CachedParentGroupComponent.Get();
}

bool USensorBase::HasParentGroupComponent() const
{
    return GetParentGroupComponent() != nullptr;
}

void USensorBase::RefreshParentCache() const
{
    CachedParentGroupComponent.Reset();

    USceneComponent* Parent = GetAttachParent();
    if (!Parent)
    {
        bParentCacheDirty = false;
        return;
    }

    AActor* Owner = GetOwner();
    if (!Owner)
    {
        bParentCacheDirty = false;
        return;
    }

    // Check if parent is root component
    if (Parent == Owner->GetRootComponent())
    {
        bParentCacheDirty = false;
        return;
    }

    // Parent is an intermediate component - cache it
    CachedParentGroupComponent = Parent;
    bParentCacheDirty = false;
}

void USensorBase::UpdateStats(float ProcessingTimeMs)
{
    CaptureStats.TotalFramesCaptured++;
    CaptureStats.TotalCaptureTime += static_cast<float>(LastTimingInfo.GetIntervalSeconds());
    CaptureStats.UpdateProcessingTime(ProcessingTimeMs);

    if (CaptureStats.TotalCaptureTime > 0.0f)
    {
        CaptureStats.AverageFPS = static_cast<float>(CaptureStats.TotalFramesCaptured) / CaptureStats.TotalCaptureTime;
    }
}
