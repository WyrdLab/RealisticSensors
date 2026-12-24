#include "CameraSensors/DVS/DVSSensor.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes
#include "Core/SensorOutput.h"
#include "CameraSensors/DVS/DVSEventGenerator_CPU.h"
#include "CameraSensors/DVS/DVSEventGenerator_GPU.h"
#include "CameraSensors/DVS/DVSMath.h"
#include "CameraSensors/DVS/DVSEvt2Encoder.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorMetadata.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/LogCategories.h"
#include "Core/PixelProcessingUtils.h"
#include "Core/PixelParallel.h"   // RS::ForEachPixelParallel
#include "Core/RecycledArrays.h"   // RS::RecycledArrays — the visualization, the widened source RGB (testbed perf 4 step 2)
#include "Engine/TextureRenderTarget2D.h"
#include "TextureResource.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/PlatformFileManager.h"
#include "Dom/JsonObject.h"
#include "CameraSensors/DVS/DVSSensorPreset.h"

UDVSSensor::UDVSSensor()
{
    ApplyRecommendedDefaults();
}

// ============================================================================
// Recommended Defaults
// ============================================================================

void UDVSSensor::ApplyRecommendedDefaults()
{
    Super::ApplyRecommendedDefaults();

    // DVS uses its own GPU compute pipeline for event generation and does not read the base
    // image back: EnqueuesBaseReadback() (the header).

    // DVS requires HDR capture for accurate intensity change detection
    CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;

    // Default DVS configuration
    Config.ProcessingMode = EDVSProcessingMode::Auto;
    Config.ReadbackMode = EDVSReadbackMode::Async;

    Outputs.Empty();
    Outputs.Add(FDVSOutputConfig(true, TEXT("raw"), EDVSOutputType::EventsCSV));
    Outputs.Add(FDVSOutputConfig(true, TEXT("raw_colorized"), EDVSOutputType::Visualization));
    Outputs.Add(FDVSOutputConfig(true, TEXT("rgb"), EDVSOutputType::SourceRGB));
}

namespace
{
    /** Every field a DVS preset sets: its dotted property path on the sensor, and the write that stamps it.
     *  THE one list: UDVSSensor::StampPreset runs each write and GetPresetOwnedPathsFor lists each path, so
     *  the fields a preset locks are the fields it stamps (testbed 2.1d T5, E1). Visit is called as
     *  Visit(Path, Write), Write as Write(Sensor). */
    template <typename FVisit>
    void ForEachPresetField(const UDVSSensorPreset& Preset, FVisit&& Visit)
    {
        // Resolution
        Visit(TEXT("ImageWidth"), [&Preset](UDVSSensor& S) { S.ImageWidth = Preset.ResolutionX; });
        Visit(TEXT("ImageHeight"), [&Preset](UDVSSensor& S) { S.ImageHeight = Preset.ResolutionY; });

        // FOV from focal length + physical sensor size, only when the preset carries a focal length
        const float FOV = Preset.ComputeFOVDegrees();
        if (FOV > 0.0f)
        {
            Visit(TEXT("FOVAngle"), [FOV](UDVSSensor& S) { S.FOVAngle = FOV; });
        }

        // Contrast thresholds
        Visit(TEXT("Config.PositiveThreshold"), [&Preset](UDVSSensor& S) { S.Config.PositiveThreshold = Preset.PositiveThreshold; });
        Visit(TEXT("Config.NegativeThreshold"), [&Preset](UDVSSensor& S) { S.Config.NegativeThreshold = Preset.NegativeThreshold; });
        Visit(TEXT("Config.SigmaPositive"), [&Preset](UDVSSensor& S) { S.Config.SigmaPositive = Preset.SigmaPositive; });
        Visit(TEXT("Config.SigmaNegative"), [&Preset](UDVSSensor& S) { S.Config.SigmaNegative = Preset.SigmaNegative; });

        // The optics' sensor width, from the preset's pixel pitch: what depth of field reads in Optical
        // mode. NOTE: stamped in every mode (it was stamped at init in Optical mode only, so a value set
        // for it was overwritten there and kept in Radiance mode); a Radiance capture (SceneColorHDR) runs
        // no post-process chain, so it is not read there, and owning it in every mode keeps the lock a
        // function of the preset alone.
        Visit(TEXT("PostProcessSettings.bOverride_DepthOfFieldSensorWidth"),
            [](UDVSSensor& S) { S.PostProcessSettings.bOverride_DepthOfFieldSensorWidth = true; });
        Visit(TEXT("PostProcessSettings.DepthOfFieldSensorWidth"),
            [&Preset](UDVSSensor& S) { S.PostProcessSettings.DepthOfFieldSensorWidth = Preset.GetSensorWidthMm(); });
    }
}

void UDVSSensor::ApplyPreset()
{
    ApplyPresetChecked();
}

bool UDVSSensor::ApplyPresetChecked()
{
    if (!SensorPreset)
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("DVSSensor: No preset assigned"));
        return true;
    }
    if (SensorPreset->ResolutionX == ImageWidth && SensorPreset->ResolutionY == ImageHeight)
    {
        StampPreset();
        return true;
    }
    // ImageWidth / ImageHeight are session-fixed: a preset of another raster takes THE path for them, which
    // refuses it while a running session records the sensor (a render target sized for one raster would
    // be read at another) and shuts an initialized sensor down for the next session.
    static const FProperty* WidthProperty = FindFProperty<FProperty>(UCameraSensorBase::StaticClass(), GET_MEMBER_NAME_CHECKED(UCameraSensorBase, ImageWidth));
    static const FProperty* HeightProperty = FindFProperty<FProperty>(UCameraSensorBase::StaticClass(), GET_MEMBER_NAME_CHECKED(UCameraSensorBase, ImageHeight));
    const FSessionFixedValue Values[] = { { WidthProperty, SensorPreset->ResolutionX }, { HeightProperty, SensorPreset->ResolutionY } };
    FString Refused;
    return FSensorInterfaceUtils::ChangeSessionFixedField(this, Values, [this] { StampPreset(); }, Refused) == ESessionFixedChange::Applied;
}

void UDVSSensor::StampPreset()
{
    check(SensorPreset);
    ForEachPresetField(*SensorPreset, [this](const TCHAR*, auto&& Write) { Write(*this); });

    Config.Validate();
    // Never empty once a preset is applied: a preset with no ModelName is named by its asset.
    AppliedPresetName = SensorPreset->ModelName.IsEmpty() ? SensorPreset->GetName() : SensorPreset->ModelName;

    UE_LOG(LogRealisticSensors, Log,
        TEXT("DVSSensor: Applied preset '%s' (%dx%d, C+=%0.3f, C-=%0.3f, FOV=%0.1f)"),
        *SensorPreset->ModelName,
        ImageWidth, ImageHeight,
        Config.PositiveThreshold, Config.NegativeThreshold,
        FOVAngle);
}

TArray<FString> UDVSSensor::GetPresetOwnedPaths() const
{
    return GetPresetOwnedPathsFor(SensorPreset);
}

FObjectPropertyBase* UDVSSensor::GetPresetProperty() const
{
    static FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(UDVSSensor::StaticClass(), GET_MEMBER_NAME_CHECKED(UDVSSensor, SensorPreset));
    return Property;
}

TArray<FString> UDVSSensor::GetPresetOwnedPathsFor(const UObject* Preset) const
{
    TArray<FString> Paths;
    if (const UDVSSensorPreset* DvsPreset = Cast<UDVSSensorPreset>(Preset))
    {
        ForEachPresetField(*DvsPreset, [&Paths](const TCHAR* Path, auto&&) { Paths.Add(Path); });
    }
    return Paths;
}

#if WITH_EDITOR
void UDVSSensor::PreEditChange(FProperty* PropertyAboutToChange)
{
    Super::PreEditChange(PropertyAboutToChange);
    bPresetBeforeEditKnown = PropertyAboutToChange && PropertyAboutToChange == GetPresetProperty();
    PresetBeforeEdit = bPresetBeforeEditKnown ? SensorPreset.Get() : nullptr;
}

void UDVSSensor::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
    Super::PostEditChangeProperty(PropertyChangedEvent);

    // A preset assigned in the editor is stamped at once, so the fields it owns — read-only from now
    // (CanEditChange) — show the values in force, not the ones it replaces at the next init.
    if (PropertyChangedEvent.MemberProperty && PropertyChangedEvent.MemberProperty == GetPresetProperty() && SensorPreset
        && !ApplyPresetChecked())
    {
        // Its raster was refused (a running session records the sensor): the assignment is put back with it.
        if (bPresetBeforeEditKnown)
        {
            SensorPreset = PresetBeforeEdit.Get();
        }
        else
        {
            UE_LOG(LogRealisticSensors, Error, TEXT("DVSSensor '%s': the refused preset could not be put back (no PreEditChange came before the edit)"),
                *GetSensorName());
        }
    }
    bPresetBeforeEditKnown = false;
    PresetBeforeEdit.Reset();
}

bool UDVSSensor::CanEditChange(const FProperty* InProperty) const
{
    return Super::CanEditChange(InProperty)
        && !FSensorInterfaceUtils::GetPresetOwnedProperties(this, SensorPreset).Contains(InProperty);
}
#endif

ETextureRenderTargetFormat UDVSSensor::GetRenderTargetFormat() const
{
    // Attempt to overcome tiny deltas in slow moving scenes. Not sure it made a difference...
    return ETextureRenderTargetFormat::RTF_RGBA32f;
}

// ============================================================================
// Sensor Lifecycle
// ============================================================================

void UDVSSensor::InitializeSensor()
{
    // Apply preset if assigned.
    // NOTE: BEFORE the base initializes: the base sizes the render target from the resolution and
    // writes sensor_config.json, which must describe the sensor that captures (`resolution`,
    // `intrinsics`, `dvs_config` beside `preset`). A preset set through attach_sensor's or
    // configure_sensor's config is first stamped here (the editor stamps one when it is assigned).
    // No session-fixed check: nothing is sized yet.
    // Test: RealisticSensors.DrivenBy.DVSConfigCarriesPresetFromInit.
    AppliedPresetName.Reset();
    if (SensorPreset)
    {
        StampPreset();
    }

    AppliedInputMode = Config.InputMode;
    bWarnedInputModeChanged = false;

    if (AppliedInputMode == EDVSInputMode::Optical)
    {
        if (CaptureSource != ESceneCaptureSource::SCS_SceneColorHDR &&
            CaptureSource != ESceneCaptureSource::SCS_FinalColorHDR)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("DVSSensor: Optical mode overrides hand-set CaptureSource=%d"),
                static_cast<int32>(CaptureSource));
        }
        SetupLockedFinalColorCapture(Config.OpticalExposureBiasEV);

        // Prime DoF overrides. FocalDistance stays at its current value (default 0),
        // which keeps DoF inert until a focus distance is set or animated — the engine
        // enables DiaphragmDOF only when DepthOfFieldFocalDistance > 0.
        PostProcessSettings.bOverride_DepthOfFieldFstop = true;
        PostProcessSettings.DepthOfFieldFstop = 1.4f;
        PostProcessSettings.bOverride_DepthOfFieldFocalDistance = true;
        // A preset's sensor width was stamped above, with the other fields it owns (ForEachPresetField).
    }
    else
    {
        // Radiance contract: the pre-post-process tap. Stale optical show flags are
        // harmless here (scene-color captures never run post-processing), so re-init
        // back from Optical only needs the source restored.
        CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;
    }

    // NOTE: the generator is created INSIDE the base's init, with the render target
    // (OnRenderTargetCreated) — before the base writes sensor_config.json, whose session_stats
    // carry the generator's `generator_request_limit`. Created after it, the config written at
    // init said 0 for a GPU generator whose limit is 4 (the session-start and session-end
    // configs said 4). An already-initialized sensor gets no new render target from the base
    // (it returns at once), so its generator is replaced here, as before.
    // Test: RealisticSensors.DVS.Config.InitConfigIsWrittenWithTheGenerator.
    const bool bWasInitialized = bIsInitialized;
    Super::InitializeSensor();
    if (bWasInitialized)
    {
        CreateGenerator();
    }

    if (!Generator || !Generator->IsInitialized())
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("DVSSensor: Failed to create DVS generator"));
        return;
    }

    if (NeedsVisualizationBuffer())
    {
        VisualizationBufferNum = ImageWidth * ImageHeight;
    }

    Stats.Reset();
    EventsExported = 0;
    BatchesExported = 0;
    LastBatch.Reset();

    // The diagnostic table's folder resolves LAZILY at the first UpdateDiagnosticLog call:
    // at InitializeSensor time the session export path may not be assigned yet
    // (observed with BP auto-record sessions — the eager path landed the CSV in
    // the global fallback dir, overwritten by every session). Re-arm it here: the
    // next frame opens the table again.
    CloseDiagnosticTable();

    UE_LOG(LogRealisticSensors, Log,
        TEXT("DVSSensor: Initialized %dx%d, Mode=%d"),
        ImageWidth, ImageHeight, static_cast<int32>(Config.ProcessingMode));
}

void UDVSSensor::TeardownSensor()
{
    // The frame steps already handed to the frame worker were exported, as far as the old in-tick export is
    // concerned: they go out first, while what their delivery reads (the live view's target, the source RGB's file
    // names, the export folder) is still there. FlushPendingEvents then discards what was not handed over, as before.
    // Test: RealisticSensors.DVS.OnWorker.FlushPointsDeliverFirst.
    FlushFrameWorker();
    FlushPendingEvents();
    CloseDiagnosticTable();

    if (Generator)
    {
        Generator->Shutdown();
        Generator.Reset();
    }

    VisualizationBufferNum = 0;
    ComputeState = MakeShared<FDVSComputeState, ESPMode::ThreadSafe>();   // nothing is in flight: flushed above
    BatchFramesInWorker.Empty();
    LastBatch.Reset();
    SourceRgbReadback.Reset();   // its destructor waits out what is in flight (FSensorAsyncReadback::Shutdown)
    SourceRgbInFlight.Empty();
    BatchesAwaitingSourceRgb.Empty();
    PendingSourceRGBFilePaths.Empty();
    CapturedDvsFrameSettings.Empty();   // their frames went with the generator
    PrevLogLuminance.Empty();

    Super::TeardownSensor();
}

void UDVSSensor::OnRecordingSessionStarted()
{
    Super::OnRecordingSessionStarted();

    // A session's first DVS window is [this, this] (ADR-0034), in direct and reattach alike: the
    // window start AND the generator's brightness reference reset TOGETHER, so the first frame
    // takes a fresh reference and emits no events rather than a change against the previous
    // session's last render. NOTE: Reset also discards batches still in flight — they belong to
    // the previous session's numbering, not this one's.
    PreviousRenderNs = INDEX_NONE;
    LastSubmittedFrameNumber = INDEX_NONE;
    if (Generator)
    {
        Generator->Reset();
    }
    // The generator's loss counters restarted with it (Reset): so does what was reported of them,
    // and the exported counts GetDVSStats lays over its stats (one counting period, the session).
    // Test: RealisticSensors.DVS.Stats.ExportedCountsArePerSession.
    NotedFailedBatches = 0;
    EventsExported = 0;
    BatchesExported = 0;
    // ...and what the captures of the previous session kept for frames whose batch Reset just
    // discarded: this session numbers its frames from the start again, and a stale entry would be
    // taken for one of them (another frame's source RGB names in its metadata).
    // Test: RealisticSensors.DVS.FrameState.ForgottenWithItsFrame.
    PendingSourceRGBFilePaths.Empty();
    CapturedDvsFrameSettings.Empty();
    // ...and so are the previous session's source RGB still in flight and the batches held for it.
    SourceRgbInFlight.Empty();
    BatchesAwaitingSourceRgb.Empty();
    SourceRgbLostFrames.Empty();
    if (SourceRgbReadback)
    {
        SourceRgbReadback->Reset();
    }
}

void UDVSSensor::OnRecordingSessionEnded()
{
    // The diagnostic table is the ending session's: close it, as the IMU closes its own, so the
    // next session's rows start its file again — at the same path too (a controller stopped and
    // started on a fixed folder, a world session restarted under the same name), where no
    // export-path change re-arms it and the next session's rows, numbered from frame 0 again,
    // were appended to this session's file. The dL reference goes with it: the next session's
    // first frame takes a fresh one (OpenDiagnosticTable), as the generator does.
    // Test: RealisticSensors.Sink.RowsFromDVSDiagnostic ("a session's end closes the table").
    // The frame steps already handed to the frame worker go out FIRST: the in-tick export had emitted them before this
    // close, and a sink that reads the table's rows and the frames' records as one stream must see the table close
    // after them, before the drained tail (the base's drain, below). Test: RealisticSensors.DVS.OnWorker.TableClosesAfterHandedOverFrames.
    FlushFrameWorker();
    CloseDiagnosticTable();

    Super::OnRecordingSessionEnded();
}

void UDVSSensor::OnExportPathChanged()
{
    Super::OnExportPathChanged();

    // Sessions can switch on an initialized sensor (StartRecording only re-inits
    // uninitialized sensors), so init-time re-arming is not enough: the cached
    // diagnostic CSV path would keep appending to the PREVIOUS session's file
    // (observed: D00_FocusSweep's diagnostic landing in the BP auto-record
    // session's dir). Re-arm here — the table at the previous folder is closed — and the
    // next row lazily opens it at the new one.
    // The dL reference resets too — a session boundary is a discontinuity.
    CloseDiagnosticTable();
    PrevLogLuminance.Reset();
}

// ============================================================================
// ProcessCapturedData
// ============================================================================

void UDVSSensor::ProcessCapturedData(const FSensorTimingInfo& TimingInfo)
{
    // A SYNCHRONOUS capture — the world's Manual mode, or an owner with bSynchronousCapture — hands
    // this frame over before it returns, as every camera does (UCameraSensorBase::PerformCapture
    // flushes its readbacks): nothing may tick this sensor again before the caller reads the frame.
    // The generator is asked to read THIS frame back on its blocking path, whatever
    // Config.ReadbackMode says (in Async mode a frame's events otherwise arrive two captures
    // later), and everything it holds is then collected and exported below, in frame order: this
    // frame and any earlier asynchronous one still in flight. The files are queued exports; the
    // capture's own flush (the caller's, as for every sensor) lands them. An ASYNCHRONOUS capture
    // is unchanged: it exports the batches that have landed.
    // Tests: RealisticSensors.DVS.Synchronous.CaptureDeliversItsFrame, .FrameCanAskForBlockingReadback.
    if (!Generator || !Generator->IsInitialized())
    {
        return;
    }

    if (!RenderTarget)
    {
        return;
    }

    if (Config.InputMode != AppliedInputMode && !bWarnedInputModeChanged)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("DVSSensor: Config.InputMode changed after init — ignored until the sensor is re-initialized"));
        bWarnedInputModeChanged = true;
    }

    // ADR-0034 decision A: the events encode the brightness change since the PREVIOUS render,
    // so they are placed in [previous render, this render] — where the change happened — and
    // that window is the frame's capture_start_ns / capture_end_ns. (Before: [this render, this
    // render + one nominal step], after the change, overlapping the next window whenever the
    // cadence was shorter than the step.) The first render after the generator starts has no
    // previous one: the window is empty, [this, this], and the generator only takes its
    // reference on it — no events. The window start advances ONLY when the generator consumed
    // the render (a failed pixel copy / missing RT resource is no reference). Tests:
    // RealisticSensors.CaptureTime.DVSWindow, .DVSWindowResets.
    const int64 RenderNs = TimingInfo.CaptureEndNs;
    const int64 WindowStartNs = PreviousRenderNs >= 0 ? FMath::Min(PreviousRenderNs, RenderNs) : RenderNs;

    // The session's backlog policy "drop" (testbed perf 3d decision 4; ESensorBacklogPolicy). The invariant: a frame the
    // generator TOOK is always delivered whole; only a frame not yet taken is dropped; and what is taken and not yet
    // handed over is bounded (MaxFramesTakenAhead). Where this frame would wait — the frame worker without room for its
    // steps, the frames taken ahead at their bound, the generator's queue at its limit, or the source RGB in flight at
    // its limit (DropsFrameByPolicy) — the WHOLE frame is dropped here, before its generator takes it: no source RGB, no
    // batch, no metadata, its number not reused, its capture-time copy released. No time window is lost: the generator
    // never saw the frame, so its brightness reference is still the last render it took, and PreviousRenderNs is not
    // moved (the window start advances only when the generator consumed a render, the rule above): the next frame's
    // window is [the last taken render, its own render], which covers the dropped frame's. The capture still hands over
    // what earlier frames have ready (as far as the worker has room). Counted (session_stats frames_dropped_by_policy;
    // the session-end Warning). Tests: RealisticSensors.BacklogPolicy.Drop.Dvs*.
    if (const TCHAR* DropReason = DropsFrameByPolicy(TimingInfo, WindowStartNs))
    {
        UE_LOG(LogRealisticSensors, Verbose,
            TEXT("DVSSensor %s: frame %lld dropped whole by the session's backlog policy \"drop\" (%s)"),
            *GetSensorName(), TimingInfo.FrameNumber, DropReason);
        Pipeline.GetRendezvous().NoteDroppedByPolicy(1);
        // Its copy (recorded by PerformCapture) goes now: a store keeps 16 entries, and a drop must never push out the
        // copy of a frame taken and still waiting (it would be refused at its export, its events in no later window).
        Pipeline.ReleaseFrame(TimingInfo.FrameNumber);
        // A capture all the same: a batch handed over from here on counts it in its pipeline_latency_frames.
        LastSubmittedFrameNumber = TimingInfo.FrameNumber;
        LandSourceRgb(/*bWait*/ false, /*bStopAtCap*/ true);
        ProcessCompletedBatches(/*bStopAtCap*/ true);
        NoteGeneratorLosses();
        return;
    }

    // What the frame's export reads of the sensor, copied now: its source RGB and its batch are exported
    // captures later (testbed perf 3d step 2c). The pipeline recorded its own copy (RecordFrame) earlier
    // in this capture.
    RecordDvsFrameSettings(TimingInfo);

    // Submit frame to DVS generator. A full queue there waits (the generators' WaitForRoom), counted here as the
    // session's generator_waits / generator_wait_ms.
    const FDVSRoomWaitStats WaitsBefore = Generator->GetRoomWaitStats();
    if (Generator->ProcessFrame(
        RenderTarget,
        TimingInfo.FrameNumber,
        WindowStartNs,
        RenderNs,
        TimingInfo.CaptureTransform,
        /*bBlockingReadback*/ TimingInfo.bSynchronous))
    {
        PreviousRenderNs = RenderNs;
    }
    const FDVSRoomWaitStats WaitsAfter = Generator->GetRoomWaitStats();
    SessionGeneratorWaits += WaitsAfter.Waits - WaitsBefore.Waits;
    SessionGeneratorWaitMs += (WaitsAfter.WaitSeconds - WaitsBefore.WaitSeconds) * 1000.0;
    LastSubmittedFrameNumber = TimingInfo.FrameNumber;   // the capture a batch exported from here on is measured against

    // Under "drop" an asynchronous capture hands earlier frames' steps over only as far as the frame worker has room:
    // a step that would wait at the cap stays where it is (a landed source RGB in flight, a batch held or in the
    // generator) and goes at a later capture, in order. Never dropped: its frame is already the generator's, and its
    // events are in no later window.
    const bool bStopAtCap = GetSessionBacklogPolicy() == ESensorBacklogPolicy::Drop && !TimingInfo.bSynchronous;

    if (ReadsSourceRgbAsync(TimingInfo) && QueueSourceRgbReadback(TimingInfo))
    {
        // NOTE (perf fix 2): the frame is read back without waiting and its source RGB emitted when it lands
        // (LandSourceRgb, in frame order); its batch is held until then (ExportOrHoldBatch), so its metadata still
        // lists them. Measured before, on the 1024x1024 issue rig: the source RGB cost ~68 ms of a ~74 ms DVS capture
        // on the game thread — the blocking ReadLinearColorPixels (a flush and, on D3D12, a wait for the whole GPU)
        // ~37 ms and the serial tonemap ~31 ms. Test: RealisticSensors.DVS.GpuReadback.OutputPin.*.
        // 2026-11-14 (testbed perf 3d step 6): the landed bytes' widen and the tonemap run on the frame worker
        // (GatherSourceRgb); the poll and the hold/order decisions stay here.
        SourceRgbInFlight.Add({ StampFrameWindow(TimingInfo, WindowStartNs) });
        // A full queue waits for what is in flight (bounded), as the generators do: the queue's own cap would drop it.
        // Counted: session_stats source_rgb_waits / source_rgb_wait_ms ("drop" never gets here: DropsFrameByPolicy).
        if (SourceRgbInFlight.Num() >= SourceRgbMaxInFlight)
        {
            double WaitSeconds = 0.0;
            LandSourceRgb(/*bWait*/ true, /*bStopAtCap*/ false, &WaitSeconds);
            ++SessionSourceRgbWaits;
            SessionSourceRgbWaitMs += WaitSeconds * 1000.0;
        }
        else
        {
            LandSourceRgb(/*bWait*/ false, bStopAtCap);
        }
    }
    else
    {
        // A synchronous capture, Blocking readback or the diagnostic log (or no RHI texture to queue): this frame's
        // source RGB is read in the capture, after every earlier one still in flight (frame order).
        // NOTE: this waits under "drop" too, deliberately: the frame is already taken, and its source RGB is read from
        // the render target NOW (a blocking read the sensor's settings ask for), so the source RGB of every earlier
        // frame must be handed over first, waiting for worker room if it must; deferring them would put this frame's
        // source RGB before theirs. Only a frame not yet taken is ever dropped. Under an asynchronous "drop" session
        // this branch is reached, with source RGB still in flight, only when the diagnostic log is switched on
        // mid-session, a readback cannot be queued (no RHI texture), or the SourceRGB output is removed mid-session
        // while earlier frames' source RGB is in flight.
        LandSourceRgb(/*bWait*/ true, /*bStopAtCap*/ false);

        // If the diagnostic is enabled, do the HDR readback once and reuse it for
        // both the diagnostic and any SourceRGB export (same render target contents).
        TArray<FLinearColor> HDRPixels;
        TArray<FLinearColor>* HDRPixelsPtr = nullptr;
        if (Config.bEnableDiagnosticLog && ReadHDRPixels(HDRPixels))
        {
            HDRPixelsPtr = &HDRPixels;
        }
        EmitCaptureOutputs(TimingInfo, WindowStartNs, HDRPixelsPtr);
    }

    // Export this capture's share: everything the generator holds (synchronous), or what has
    // landed (asynchronous). Each frame with the settings of its own capture (ExportBatch).
    if (TimingInfo.bSynchronous)
    {
        ExportFlushedBatches(/*bAtSessionEnd*/ false);
    }
    else
    {
        ProcessCompletedBatches(bStopAtCap);
    }
    NoteGeneratorLosses();
}

int32 UDVSSensor::CountFramesTakenAhead() const
{
    // Every frame the generator took and whose batch is not yet handed to the frame worker: what the generator holds,
    // ready or not (its GetPendingCount: the GPU generator's requests, the CPU generator's queued frames and computed
    // batches), and the batches held for their source RGB. A frame whose source RGB is in flight is one of them (its
    // batch is in the generator or held). Each holds a capture-time copy in both stores until its batch is handed over.
    return (Generator ? Generator->GetPendingCount() : 0) + BatchesAwaitingSourceRgb.Num();
}

const TCHAR* UDVSSensor::DropsFrameByPolicy(const FSensorTimingInfo& TimingInfo, int64 WindowStartNs)
{
    // NOTE: the DVS's own drop decision, beside the pipeline's (FSensorFramePipeline::ExportDecidedFrame), because a
    // DVS frame must be dropped BEFORE its generator takes it (a taken frame is always delivered whole), at its
    // capture, not at a gather. It shares the pipeline's room test (MakeFrameWorkerRoom), copy release
    // (ReleaseFrame) and account (FReadbackRendezvous::NoteDroppedByPolicy). RS ADR-0049 decision 6.
    // FIRST, and with no side effect before it: "wait" and a synchronous capture never drop (the latter is delivered
    // inside the call), so the default path is today's.
    if (GetSessionBacklogPolicy() != ESensorBacklogPolicy::Drop || TimingInfo.bSynchronous)
    {
        return nullptr;
    }
    // What has landed goes first, as far as the worker has room once the steps that have FINISHED are delivered
    // (HasRoomForStep): so the room asked for below is what is left for THIS frame, and only a source RGB truly still
    // in flight, or one the worker truly has no room for, counts against its limit. (A first cut stopped at a worker
    // that merely READ full, and then dropped the frame as "source RGB at its limit" where "wait" would not have
    // blocked.) Test: RealisticSensors.BacklogPolicy.Drop.DvsCollectsBeforeDropping.
    const bool bAsyncRgb = ReadsSourceRgbAsync(TimingInfo);
    if (bAsyncRgb)
    {
        LandSourceRgb(/*bWait*/ false, /*bStopAtCap*/ true);
    }
    // Room for every step of this frame (two with a source RGB output), once finished steps are delivered.
    if (!Pipeline.MakeFrameWorkerRoom(HasSourceRgbOutput(Outputs) ? 2 : 1))
    {
        return TEXT("its frame worker has no room for the frame's steps");
    }
    // The frames taken and not yet handed over, this one included, stay within the bound: each holds a copy in stores
    // of 16 entries and, on the GPU generator, a readback payload.
    if (CountFramesTakenAhead() + 1 > MaxFramesTakenAhead)
    {
        return TEXT("its frames taken and not yet handed over are at their bound");
    }
    if (!Generator->HasRoomForFrame(RenderTarget, WindowStartNs, TimingInfo.CaptureEndNs, /*bBlockingReadback*/ false))
    {
        return TEXT("its event generator's queue is full");
    }
    // This frame's source RGB would bring the queue to the limit at which the capture waits.
    if (bAsyncRgb && SourceRgbInFlight.Num() + 1 >= SourceRgbMaxInFlight)
    {
        return TEXT("its source RGB readbacks in flight are at their limit");
    }
    return nullptr;
}

void UDVSSensor::EmitCaptureOutputs(const FSensorTimingInfo& TimingInfo, int64 WindowStartNs, TArray<FLinearColor>* HDRPixels)
{
    // What a capture emits itself — the diagnostic row, the source RGB — carries the frame's
    // WINDOW, as the frame's metadata and visualization do: every record of a DVS frame starts
    // at the previous render (ADR-0034 decision A). The capture's own timing is the instant of
    // this render; without the stamp below the source RGB record would say [this, this] while
    // the same frame's metadata says [previous, this].
    // Test: RealisticSensors.Sink.RecordsFromDVSFrame ("the capture's own records").
    const FSensorTimingInfo FrameTimingInfo = StampFrameWindow(TimingInfo, WindowStartNs);

    // NOTE: the diagnostic row is emitted inside the frame's capture (the log reads the target there), so the
    // sensor it reads (Config, the table, the sinks) is the capture-time sensor. It stays on the game thread: it
    // is the table's state (its reference frame, its file), not a frame's; and its per-pixel loops with it (the log
    // reads the target in the capture anyway, a blocking read: never the Async path).
    if (HDRPixels && Config.bEnableDiagnosticLog)
    {
        UpdateDiagnosticLog(FrameTimingInfo, *HDRPixels);
    }

    // The source RGB reuses the pixels the caller read (moved: nothing reads them after this), else reads them.
    FSourceRgbPixels Pixels;
    if (HDRPixels)
    {
        Pixels.Read = MoveTemp(*HDRPixels);
    }
    GatherSourceRgb(FrameTimingInfo, MoveTemp(Pixels));
}

void UDVSSensor::RecordDvsFrameSettings(const FSensorTimingInfo& TimingInfo)
{
    // NOTE: here, not in RecordFrameSettings: the copy carries the capture's camera, which travels in the
    // capture's timing, and RecordFrameSettings is given only the frame number. ProcessCapturedData runs in
    // the same PerformCapture, after it, and nothing between them changes what is copied.
    FDVSFrameSettings& Settings = CapturedDvsFrameSettings.Capture(TimingInfo.FrameNumber);
    Settings.Outputs = Outputs;
    Settings.BackgroundColor = Config.BackgroundColor;
    Settings.PositiveColor = Config.PositiveColor;
    Settings.NegativeColor = Config.NegativeColor;
    // Capture-time optics travel with the frame (1-2 frame GPU latency): same invariant as
    // CaptureTransform — never read component state at export time.
    if (AppliedInputMode == EDVSInputMode::Optical)
    {
        Settings.Optics = FVector2D(PostProcessSettings.DepthOfFieldFocalDistance, PostProcessSettings.DepthOfFieldFstop);
    }
    // The frame's capture-time camera travels with the frame, as its optics do: its batch comes back
    // captures later, and the image record emitted then (the event visualization) carries the camera the
    // frame was captured with, never the sensor's camera of that moment.
    // Test: RealisticSensors.Sink.RecordsFromDVSFrame.
    Settings.Camera = TimingInfo.CameraIntrinsics;
}

void UDVSSensor::GatherSourceRgb(const FSensorTimingInfo& FrameTimingInfo, FSourceRgbPixels&& Pixels)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_GatherSourceRgb);
    // The frame's source RGB, with the settings it was captured with: its Outputs (the DVS's copy), its identity,
    // sinks and raster (the base's). Both are READ, not taken: the frame's batch, exported after this, takes
    // them (ExportBatch). Tests: RealisticSensors.DVS.CaptureTimeSettings.*.
    const int64 Frame = FrameTimingInfo.FrameNumber;
    const FDVSFrameSettings* FrameSettings = CapturedDvsFrameSettings.Find(Frame);
    if (!FrameSettings)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("DVSSensor %s: frame %lld has no capture-time DVS settings; its source RGB is not exported"),
            *GetSensorName(), Frame);
        return;
    }
    if (!HasSourceRgbOutput(FrameSettings->Outputs))
    {
        return;
    }

    // The HDR the caller has (a landed readback, the diagnostic path's read) when it is the raster's; otherwise read
    // the target, which only a capture does (the pixels are this one's).
    // NOTE: ImageWidth x ImageHeight is session-fixed (GetSessionFixedRange), and the source RGB queue is sized
    // to it: the raster of every frame in flight.
    const int32 RasterPixels = ImageWidth * ImageHeight;
    const bool bHavePixels = Pixels.bLanded ? Pixels.Landed.Width * Pixels.Landed.Height == RasterPixels
                                            : Pixels.Read.Num() == RasterPixels;
    if (!bHavePixels)
    {
        Pixels = FSourceRgbPixels();
        if (!ReadHDRPixels(Pixels.Read))
        {
            return;
        }
    }

    FSensorFrameSettings Settings;
    if (!Pipeline.TakeFrameSettings(Frame, Settings, /*bKeepSettings*/ true))
    {
        return;   // an Error logged; its batch's step logs another
    }
    TArray<FDVSOutputConfig> SourceOutputs;
    for (const FDVSOutputConfig& OutputConfig : FrameSettings->Outputs)
    {
        if (OutputConfig.IsValid() && OutputConfig.OutputType == EDVSOutputType::SourceRGB)
        {
            SourceOutputs.Add(OutputConfig);
        }
    }
    const FIntPoint Raster = GetFrameRaster(FrameTimingInfo, Settings);

    // NOTE: the pixels' widen and tonemap run on the frame worker. On the game thread they were, per frame at
    // 1024x1024 (the testbed's issue rig, traced after perf 3d step 5): RS_Readback_WidenToLinear 15.9 ms,
    // RS_Pixel_AutoExposure 7.4 ms, RS_Pixel_ToneMapHDR 3.7 ms. The computing owns the pixels and the copies; the poll
    // and the order stay here.
    SubmitFrameStep(Frame, FDVSFrameStep::EKind::SourceRgb, MoveTemp(Settings),
        [FrameTimingInfo, Pixels = MoveTemp(Pixels), SourceOutputs = MoveTemp(SourceOutputs), Raster]() mutable
        {
            return ComputeSourceRgb(FrameTimingInfo, MoveTemp(Pixels), SourceOutputs, Raster);
        });
}

FSensorFrameOutput UDVSSensor::ComputeSourceRgb(const FSensorTimingInfo& FrameTimingInfo, FSourceRgbPixels&& Pixels,
    const TArray<FDVSOutputConfig>& SourceOutputs, FIntPoint Raster)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_ComputeSourceRgb);
    FSensorFrameOutput Out;
    Out.Timing = FrameTimingInfo;
    TSharedRef<FDVSFrameStep, ESPMode::ThreadSafe> Step = MakeShared<FDVSFrameStep, ESPMode::ThreadSafe>();
    Step->Kind = FDVSFrameStep::EKind::SourceRgb;
    Step->FrameNumber = FrameTimingInfo.FrameNumber;
    Out.Extension = Step;

    // The landed source RGB is read where it landed (testbed perf 4 step 2): RGBA32f, the queue's format, is a view of
    // the landed bytes (FPixelProcessingUtils::ViewHdr32f), where the widen the HDR poll ran (RS_Readback_WidenToLinear)
    // copied all of it, 16 MB a frame at 1024x1024, into an array the tonemap only reads: the same floats either way.
    // An RGBA16f frame is still widened. It cannot fail: the gather handed over only a frame of the raster.
    TArray<FLinearColor> Widened;   // taken from the recycler by the widen (testbed perf 4 step 2), given back here
    const RS::RecycledArrays::TGiveOnExit<FLinearColor> GiveWidened{ &Widened };
    TConstArrayView<FLinearColor> HDRPixels = Pixels.Read;
    if (Pixels.bLanded && !FPixelProcessingUtils::ViewHdr32f(Pixels.Landed, HDRPixels))
    {
        if (!FSensorAsyncReadback::ConvertToLinear(Pixels.Landed, Widened))
        {
            return Out;
        }
        HDRPixels = Widened;
    }

    // Tonemap HDR to LDR, with this frame's own auto-exposure (computed from its pixels alone: nothing carries over
    // from the frame before). The tonemapped buffer is MOVED into one payload, which every SourceRGB output's record
    // shares (a payload is immutable): no copy per output.
    TArray<FColor> Ldr;
    FPixelProcessingUtils::ExtractRGBFromHDR(HDRPixels, Ldr, 0.0f);
    const FSensorPayloadRef Payload = FSensorPayload::MakeLdr(MoveTemp(Ldr));
    for (const FDVSOutputConfig& OutputConfig : SourceOutputs)
    {
        FSensorFrameRecord& Record = Out.Records.Emplace_GetRef(Payload);
        Record.Channel = OutputConfig.Subfolder;
        Record.Extension = OutputConfig.GetExtension();
        Record.Encoding = ESensorPixelEncoding::Bgra8Color;
        Record.Format = OutputConfig.ImageFormat;
        Record.Quality = OutputConfig.Quality;
        Record.Raster = Raster;
        Record.Camera = FrameTimingInfo.CameraIntrinsics;
    }
    return Out;
}

bool UDVSSensor::SubmitFrameStep(int64 Frame, FDVSFrameStep::EKind Kind, FSensorFrameSettings&& Settings,
    FSensorFrameCompute&& Compute)
{
    // NOTE: the DVS hands a frame to the shared pipeline in TWO steps (its source RGB when it lands, then its batch
    // when the generator hands it back), through the pipeline's SubmitFrameCompute, not the rendezvous's gather
    // (RS ADR-0049 decision 2): a DVS frame is completed by its event generator, not by readback queues the rendezvous
    // could pair, and its batch's metadata lists the source RGB's files, so the source RGB goes first. The hold and
    // order logic that decides when each step goes (LandSourceRgb, ExportOrHoldBatch) is the DVS's own, on the game
    // thread; the computing, the delivery, the flush points and the accounting are the shared pipeline's.
    return Pipeline.SubmitFrameCompute(Frame, MoveTemp(Settings), MoveTemp(Compute));
}

bool UDVSSensor::HasRoomForStep(bool bStopAtCap)
{
    // MakeFrameWorkerRoom delivers the finished steps only when the worker reads full, and never waits: a step is held
    // back only where "wait" would have blocked in SubmitFrameCompute's cap wait.
    return !bStopAtCap || Pipeline.MakeFrameWorkerRoom(1);
}

bool UDVSSensor::QueueSourceRgbReadback(const FSensorTimingInfo& TimingInfo)
{
    // A target with no RHI texture (NullRHI) cannot be queued: the capture's own read finds nothing either, as before.
    const FTextureRenderTargetResource* Resource = RenderTarget ? RenderTarget->GameThread_GetRenderTargetResource() : nullptr;
    return Resource && Resource->GetRenderTargetTexture().IsValid() && SourceRgbReadback->EnqueueReadback(RenderTarget, TimingInfo);
}

FSensorTimingInfo UDVSSensor::StampFrameWindow(const FSensorTimingInfo& TimingInfo, int64 WindowStartNs)
{
    FSensorTimingInfo FrameTimingInfo = TimingInfo;
    FrameTimingInfo.CaptureStartNs = WindowStartNs;
    FrameTimingInfo.IntervalNs = TimingInfo.CaptureEndNs - WindowStartNs;
    return FrameTimingInfo;
}

bool UDVSSensor::HasSourceRgbOutput(const TArray<FDVSOutputConfig>& InOutputs)
{
    for (const FDVSOutputConfig& OutputConfig : InOutputs)
    {
        if (OutputConfig.IsValid() && OutputConfig.OutputType == EDVSOutputType::SourceRGB)
        {
            return true;
        }
    }
    return false;
}

bool UDVSSensor::ReadsSourceRgbAsync(const FSensorTimingInfo& TimingInfo) const
{
    // NOTE: read at the capture (ProcessCapturedData): the sensor now is the frame's capture-time sensor. Whether the
    // target can be queued is QueueSourceRgbReadback's.
    return !TimingInfo.bSynchronous && Config.IsAsyncReadback() && !Config.bEnableDiagnosticLog && HasSourceRgbOutput(Outputs)
        && SourceRgbReadback && SourceRgbReadback->IsInitialized() && RenderTarget;
}

void UDVSSensor::LandSourceRgb(bool bWait, bool bStopAtCap, double* OutWaitSeconds)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_LandSourceRgb);
    // NOTE: the DVS's own ordered poll of its source RGB queue, beside the rendezvous (ADR-0035) every other camera
    // queue goes through: the source RGB is a companion of a frame whose primary part (the batch) comes from the event
    // generator, not from a readback queue the rendezvous could pair it with. It uses the shared raw poll
    // (FSensorAsyncReadback::PollRawForFrame), and the conversion runs on the frame worker (RS ADR-0049).
    if (SourceRgbInFlight.Num() == 0 || !SourceRgbReadback)
    {
        return;
    }
    if (bWait)
    {
        const double WaitStart = FPlatformTime::Seconds();
        SourceRgbReadback->FlushPending();   // bounded: FSensorAsyncReadback::RequiredFlushTimeoutSeconds (5 s)
        if (OutWaitSeconds)
        {
            *OutWaitSeconds = FPlatformTime::Seconds() - WaitStart;
        }
    }
    // NOTE (perf fix 2 review): a frame's source RGB is given up only when it can never land (its copy failed, or the
    // queue no longer holds it) or after a WAIT that did not bring it (the flush above: a full in-flight queue, a
    // synchronous capture, the session end) — never for being some captures old: a GPU-bound or headless run that
    // lags several captures still gets every source RGB. A give-up is kept with its reason (SourceRgbLostFrames) and
    // counted when the frame is exported (ExportBatch).
    // Tests: RealisticSensors.DVS.GpuReadback.SourceRgb.HeldThenGivenUp, .LagDoesNotLoseIt.
    while (SourceRgbInFlight.Num() > 0)
    {
        if (!HasRoomForStep(bStopAtCap))
        {
            break;   // "drop": a landed source RGB waits in flight for room rather than the capture for the worker
        }
        const FSensorTimingInfo FrameTimingInfo = SourceRgbInFlight[0].FrameTimingInfo;
        const int64 Frame = FrameTimingInfo.FrameNumber;
        bool bCopyFailed = false;
        {
            TArray<FReadbackEntrySnapshot> Entries;
            SourceRgbReadback->Snapshot(Entries);
            for (const FReadbackEntrySnapshot& E : Entries)
            {
                bCopyFailed |= E.Frame == Frame && E.bFailed;
            }
        }
        FSourceRgbPixels Pixels;
        FSensorTimingInfo Landed;
        const FSensorAsyncReadback::EFramePollVerdict Verdict = SourceRgbReadback->PollRawForFrame(Frame, Pixels.Landed, Landed);
        // NOTE: the readback queue, the frames in flight and the give-up verdicts are the hold/order logic's
        // state: polled and kept on the game thread. The poll hands the landed bytes over unconverted (moved out of
        // the copy's buffer): the frame worker reads them (ComputeSourceRgb: an RGBA32f frame where it landed, an
        // RGBA16f one widened). ImageWidth x ImageHeight is session-fixed (the queue's size).
        if (Verdict == FSensorAsyncReadback::EFramePollVerdict::Matched
            && Pixels.Landed.Width * Pixels.Landed.Height == ImageWidth * ImageHeight)
        {
            Pixels.bLanded = true;
            GatherSourceRgb(FrameTimingInfo, MoveTemp(Pixels));   // with the frame's capture-time settings
        }
        else if (Verdict == FSensorAsyncReadback::EFramePollVerdict::Pending && !bWait)
        {
            break;   // still in flight: the frames behind it wait (frame order)
        }
        else
        {
            const bool bTimedOut = Verdict == FSensorAsyncReadback::EFramePollVerdict::Pending;
            if (bTimedOut)
            {
                int32 Ready = 0, Failed = 0, InFlight = 0;
                SourceRgbReadback->DiscardThrough(Frame, Ready, Failed, InFlight);
            }
            SourceRgbLostFrames.Add(Frame, bTimedOut ? FReadbackRendezvous::ECompanion::TimedOut
                : bCopyFailed ? FReadbackRendezvous::ECompanion::CopyFailed : FReadbackRendezvous::ECompanion::Missed);
            UE_LOG(LogRealisticSensors, Warning, TEXT("DVSSensor: '%s' source RGB of frame %lld was not read back (%s): the frame has none"),
                *GetSensorName(), Frame, bTimedOut ? TEXT("not landed after the wait") : bCopyFailed ? TEXT("its copy failed") : TEXT("dropped by its queue"));
        }
        SourceRgbInFlight.RemoveAt(0);
    }
}

void UDVSSensor::ExportOrHoldBatch(FDVSEventBatch&& Batch)
{
    const int64 Frame = Batch.FrameNumber;
    const bool bRgbInFlight = SourceRgbInFlight.ContainsByPredicate(
        [Frame](const FSourceRgbInFlight& In) { return In.FrameTimingInfo.FrameNumber == Frame; });
    if (bRgbInFlight || BatchesAwaitingSourceRgb.Num() > 0)
    {
        BatchesAwaitingSourceRgb.Add(MoveTemp(Batch));   // in order behind what already waits
        return;
    }
    if (ExportBatch(MoveTemp(Batch)))
    {
        Pipeline.GetRendezvous().NoteExportedWithoutQueues(1, /*bAtSessionEnd*/ false);   // session_stats
    }
}

int32 UDVSSensor::ExportBatchesAwaitingSourceRgb(bool bAtSessionEnd, bool bStopAtCap)
{
    int32 Exported = 0;
    while (BatchesAwaitingSourceRgb.Num() > 0)
    {
        if (!HasRoomForStep(bStopAtCap))
        {
            break;   // "drop": held for room, as LandSourceRgb holds a landed source RGB
        }
        const int64 Frame = BatchesAwaitingSourceRgb[0].FrameNumber;
        if (SourceRgbInFlight.ContainsByPredicate([Frame](const FSourceRgbInFlight& In) { return In.FrameTimingInfo.FrameNumber == Frame; }))
        {
            break;
        }
        FDVSEventBatch Batch = MoveTemp(BatchesAwaitingSourceRgb[0]);
        BatchesAwaitingSourceRgb.RemoveAt(0);
        // NOTE: no export flush here at the session end: the batch's records are emitted at its delivery, and the
        // base's session-end flush of the frame worker empties the export queue before each delivered step.
        if (ExportBatch(MoveTemp(Batch)))
        {
            Pipeline.GetRendezvous().NoteExportedWithoutQueues(1, bAtSessionEnd);
            ++Exported;
        }
    }
    return Exported;
}

void UDVSSensor::NoteDiscardedFrames(int32 Count)
{
    // NOTE (perf fix 2 review): a frame whose events were made but never exported — held for its source RGB, or still
    // in the generator — when the generator is replaced or flushed (FlushPendingEvents, a new render target) is lost,
    // and named as the generator's other losses are: `generator_frames_dropped_incomplete`.
    // Test: RealisticSensors.DVS.Synchronous.DiscardedFramesAreCounted.
    if (Count > 0)
    {
        SessionGeneratorDroppedIncomplete += Count;
        Pipeline.GetRendezvous().NoteLostWithoutQueues(Count);
        UE_LOG(LogRealisticSensors, Warning, TEXT("DVSSensor: '%s' discarded %d frame(s) whose events were not exported"),
            *GetSensorName(), Count);
    }
}

void UDVSSensor::OnRenderTargetCreated()
{
    // The generator is sized to the render target, so it is made with it: at InitializeSensor
    // (see the NOTE there) and whenever the target is recreated (a resolution change).
    if (Generator)
    {
        NoteDiscardedFrames(BatchesAwaitingSourceRgb.Num() + Generator->GetPendingCount());
        Generator->Shutdown();
    }
    CreateGenerator();

    // The source RGB's readback queue is sized to the target too (RGBA32f, GetRenderTargetFormat).
    SourceRgbReadback = MakeUnique<FSensorAsyncReadback>();
    if (!SourceRgbReadback->Initialize(ImageWidth, ImageHeight, ESensorReadbackFormat::Hdr32f))
    {
        SourceRgbReadback.Reset();
    }
    SourceRgbInFlight.Empty();
    BatchesAwaitingSourceRgb.Empty();
    SourceRgbLostFrames.Empty();

    if (NeedsVisualizationBuffer())
    {
        VisualizationBufferNum = ImageWidth * ImageHeight;
    }
}

// ============================================================================
// Metadata
// ============================================================================

void UDVSSensor::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Super::PopulateConfigMetadata(Builder);

    // The preset whose values are IN FORCE (the one ApplyPreset last stamped — at init), not
    // whatever SensorPreset points at now: one assigned after init is applied at the next init.
    // "None" only when no preset was applied.
    Builder.AddCustomField(TEXT("preset"), AppliedPresetName.IsEmpty() ? FString(TEXT("None")) : AppliedPresetName);

    // DVS configuration
    TSharedPtr<FJsonObject> DVSConfigObj = MakeShared<FJsonObject>();
    DVSConfigObj->SetNumberField(TEXT("positive_threshold"), Config.PositiveThreshold);
    DVSConfigObj->SetNumberField(TEXT("negative_threshold"), Config.NegativeThreshold);
    DVSConfigObj->SetNumberField(TEXT("sigma_positive"), Config.SigmaPositive);
    DVSConfigObj->SetNumberField(TEXT("sigma_negative"), Config.SigmaNegative);
    DVSConfigObj->SetNumberField(TEXT("refractory_period_ns"), static_cast<double>(Config.RefractoryPeriodNs));
    DVSConfigObj->SetBoolField(TEXT("use_log_intensity"), Config.bUseLogIntensity);
    DVSConfigObj->SetNumberField(TEXT("log_epsilon"), Config.LogEpsilon);
    DVSConfigObj->SetStringField(TEXT("processing_mode"), UEnum::GetValueAsString(Config.ProcessingMode));
    DVSConfigObj->SetStringField(TEXT("readback_mode"), UEnum::GetValueAsString(Config.ReadbackMode));
    DVSConfigObj->SetNumberField(TEXT("max_events_per_frame"), Config.MaxEventsPerFrame);
    DVSConfigObj->SetStringField(TEXT("input_mode"), UEnum::GetValueAsString(Config.InputMode));
    if (Config.InputMode == EDVSInputMode::Optical)
    {
        DVSConfigObj->SetNumberField(TEXT("optical_exposure_bias_ev"), Config.OpticalExposureBiasEV);
        if (SensorPreset)
        {
            DVSConfigObj->SetNumberField(TEXT("dof_sensor_width_mm"), SensorPreset->GetSensorWidthMm());
        }
    }

    // Timestamp configuration
    DVSConfigObj->SetStringField(TEXT("timestamp_mode"), UEnum::GetValueAsString(Config.TimestampMode));
    DVSConfigObj->SetStringField(TEXT("timestamp_seeding"), UEnum::GetValueAsString(Config.TimestampSeeding));
    DVSConfigObj->SetNumberField(TEXT("sigma_timestamp"), Config.SigmaTimestamp);
    DVSConfigObj->SetNumberField(TEXT("timestamp_seed"), Config.TimestampSeed);

    // Threshold mismatch configuration
    DVSConfigObj->SetNumberField(TEXT("threshold_mismatch_seed"), Config.ThresholdMismatchSeed);

    // Diagnostics
    DVSConfigObj->SetBoolField(TEXT("enable_diagnostic_log"), Config.bEnableDiagnosticLog);

    Builder.AddCustomObject(TEXT("dvs_config"), DVSConfigObj);

    // Unified outputs
    TArray<TSharedPtr<FJsonValue>> OutputsArray;
    for (const FDVSOutputConfig& OutputConfig : Outputs)
    {
        TSharedPtr<FJsonObject> OutputObj = MakeShared<FJsonObject>();
        OutputObj->SetBoolField(TEXT("enabled"), OutputConfig.bEnabled);
        OutputObj->SetStringField(TEXT("subfolder"), OutputConfig.Subfolder);
        OutputObj->SetStringField(TEXT("output_type"), UEnum::GetValueAsString(OutputConfig.OutputType));

        if (OutputConfig.IsImageOutput())
        {
            OutputObj->SetStringField(TEXT("format"), UEnum::GetValueAsString(OutputConfig.ImageFormat));
            if (OutputConfig.ImageFormat == EImageExportFormat::JPG)
            {
                OutputObj->SetNumberField(TEXT("quality"), OutputConfig.Quality);
            }
        }

        OutputsArray.Add(MakeShared<FJsonValueObject>(OutputObj));
    }
    Builder.GetJsonObject()->SetArrayField(TEXT("outputs"), OutputsArray);

    // Visualization colors
    TSharedPtr<FJsonObject> ColorsObj = MakeShared<FJsonObject>();

    FColor PosColor = Config.PositiveColor.ToFColor(true);
    TArray<TSharedPtr<FJsonValue>> PosColorArray;
    PosColorArray.Add(MakeShared<FJsonValueNumber>(PosColor.R));
    PosColorArray.Add(MakeShared<FJsonValueNumber>(PosColor.G));
    PosColorArray.Add(MakeShared<FJsonValueNumber>(PosColor.B));
    ColorsObj->SetArrayField(TEXT("positive_event_rgb"), PosColorArray);

    FColor NegColor = Config.NegativeColor.ToFColor(true);
    TArray<TSharedPtr<FJsonValue>> NegColorArray;
    NegColorArray.Add(MakeShared<FJsonValueNumber>(NegColor.R));
    NegColorArray.Add(MakeShared<FJsonValueNumber>(NegColor.G));
    NegColorArray.Add(MakeShared<FJsonValueNumber>(NegColor.B));
    ColorsObj->SetArrayField(TEXT("negative_event_rgb"), NegColorArray);

    FColor BgColor = Config.BackgroundColor.ToFColor(true);
    TArray<TSharedPtr<FJsonValue>> BgColorArray;
    BgColorArray.Add(MakeShared<FJsonValueNumber>(BgColor.R));
    BgColorArray.Add(MakeShared<FJsonValueNumber>(BgColor.G));
    BgColorArray.Add(MakeShared<FJsonValueNumber>(BgColor.B));
    ColorsObj->SetArrayField(TEXT("background_rgb"), BgColorArray);

    Builder.AddCustomObject(TEXT("visualization_colors"), ColorsObj);

    // Output subfolders
    TArray<FString> Subfolders = SensorOutputHelpers::GetOutputSubfolders(
        Outputs,
        CommonSettings.bExportFrameMetadata ? CommonSettings.MetadataSubfolder : FString());
    Builder.AddCustomArray(TEXT("output_subfolders"), Subfolders);
}

void UDVSSensor::PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const
{
    // Only inside a batch step's delivery (DeliverFrameMetadata, ExportingFrame): everything below is that frame's, never the
    // sensor's now.
    checkf(ExportingFrame, TEXT("UDVSSensor::PopulateFrameMetadata outside a frame's export"));
    const FDVSFrameStep& Exporting = *ExportingFrame;

    // The batch's pose: the frame's at its capture.
    FSensorTimingInfo CorrectTimingInfo = TimingInfo;
    CorrectTimingInfo.CaptureTransform = Exporting.CaptureTransform;

    Super::PopulateFrameMetadata(CorrectTimingInfo, Builder);

    // DVS-specific stats: the batch's counts, made by its computing on the frame worker (ComputeBatch).
    TSharedPtr<FJsonObject> DVSStatsObj = MakeShared<FJsonObject>();
    DVSStatsObj->SetNumberField(TEXT("event_count"), Exporting.EventCount);
    DVSStatsObj->SetNumberField(TEXT("positive_events"), Exporting.PositiveEvents);
    DVSStatsObj->SetNumberField(TEXT("negative_events"), Exporting.NegativeEvents);
    DVSStatsObj->SetNumberField(TEXT("positive_ratio"), Exporting.PositiveRatio);
    // MEASURED for this frame: how many captures after its own its batch was handed over — 0 when
    // inside its own capture (a synchronous capture, the CPU generator, Blocking readback). It
    // was the generator's nominal constant, which read 2 for a frame delivered in its capture.
    // NOTE: measured when the generator hands the batch over (ExportBatch, the gather), never at the delivery a
    // capture later: the frame worker's extra tick is not the generator's latency.
    // Tests: RealisticSensors.DVS.Synchronous.CaptureDeliversItsFrame, RealisticSensors.DVS.OnWorker.LatencyAsBefore.
    DVSStatsObj->SetNumberField(TEXT("pipeline_latency_frames"), Exporting.LatencyFrames);
    // A frame whose source RGB was given up (LandSourceRgb) says so; absent on every other frame.
    if (Exporting.bSourceRgbLost)
    {
        DVSStatsObj->SetBoolField(TEXT("source_rgb_lost"), true);
    }
    // The event window is the frame's own capture_start_ns / capture_end_ns (ADR-0034); the
    // copies dvs_stats carried (and its float capture_world_time) are gone — one place only.
    Builder.AddCustomObject(TEXT("dvs_stats"), DVSStatsObj);

    // Optical mode: a frame captured in it carries its optics (RecordDvsFrameSettings).
    if (const TOptional<FVector2D>& Optics = Exporting.Optics; Optics.IsSet())
    {
        // Capture-contract addition (spec §Metadata): consumed by the RSForge
        // focus-sweep lane. Unreal units (cm), from the capture-time snapshot.
        TSharedPtr<FJsonObject> OpticsObj = MakeShared<FJsonObject>();
        OpticsObj->SetNumberField(TEXT("focus_distance"), Optics->X);
        OpticsObj->SetNumberField(TEXT("fstop"), Optics->Y);
        Builder.AddCustomObject(TEXT("optics"), OpticsObj);
    }
}

// ============================================================================
// Configuration
// ============================================================================

void UDVSSensor::SetConfig(const FDVSConfig& NewConfig)
{
    const bool bProcessingChanged = Config.ProcessingMode != NewConfig.ProcessingMode;
    const bool bModeChanged = bProcessingChanged || (Config.ReadbackMode != NewConfig.ReadbackMode);

    // NOTE: a mode change rebuilds the generator, which drops the events pending in the old one
    // unexported: refused whole while a running session records the sensor (owner, testbed 2.1i).
    // Test: RealisticSensors.DVS.SetConfig.ModeChangeRefusedMidSession.
    FString RecordedBy;
    if (bModeChanged && FSensorInterfaceUtils::IsInRunningSession(this, RecordedBy))
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("DVSSensor '%s': SetConfig refused: '%s' rebuilds the event generator, and %s is recording the sensor ")
            TEXT("-- change it between sessions; nothing was applied"),
            *GetSensorName(), bProcessingChanged ? TEXT("ProcessingMode") : TEXT("ReadbackMode"), *RecordedBy);
        return;
    }

    Config = NewConfig;
    Config.Validate();

    if (bModeChanged && Generator)
    {
        FlushPendingEvents();
        CreateGenerator();
    }
    else if (Generator)
    {
        Generator->UpdateConfig(Config);
    }
}

void UDVSSensor::SetThresholds(float Positive, float Negative)
{
    Config.PositiveThreshold = FMath::Clamp(Positive, 0.01f, 1.0f);
    Config.NegativeThreshold = FMath::Clamp(Negative, 0.01f, 1.0f);

    if (Generator)
    {
        Generator->UpdateConfig(Config);
    }
}

// ============================================================================
// Event Access
// ============================================================================

bool UDVSSensor::HasPendingEvents() const
{
    return Generator && Generator->HasPendingResults();
}

FDVSPipelineStats UDVSSensor::GetDVSStats() const
{
    FDVSPipelineStats Out = Generator ? Generator->GetStats() : Stats;
    Out.TotalEventsExported = EventsExported;
    Out.TotalBatchesExported = BatchesExported;
    return Out;
}

int32 UDVSSensor::GetPipelineLatency() const
{
    if (Generator)
    {
        return Generator->GetTypicalLatencyFrames();
    }
    return 0;
}

void UDVSSensor::FlushPendingEvents()
{
    // The frame steps already handed to the frame worker were exported (counted, their batch GetLastBatch's): they go
    // out first, before anything is discarded. Test: RealisticSensors.DVS.OnWorker.FlushPointsDeliverFirst.
    FlushFrameWorker();
    if (!Generator)
    {
        return;
    }

    // Every frame this discards is counted once: the held ones and all the generator holds, landed or in flight
    // (its in-flight ones go with it when it is replaced or shut down, the callers' next step).
    NoteDiscardedFrames(BatchesAwaitingSourceRgb.Num() + Generator->GetPendingCount());
    SourceRgbLostFrames.Empty();
    if (BatchesAwaitingSourceRgb.Num() > 0)
    {
        LastBatch = MakeShared<const FDVSEventBatch, ESPMode::ThreadSafe>(MoveTemp(BatchesAwaitingSourceRgb.Last()));
        BatchesAwaitingSourceRgb.Empty();
    }
    FDVSEventBatch Batch;
    while (Generator->PollResults(Batch))
    {
        LastBatch = MakeShared<const FDVSEventBatch, ESPMode::ThreadSafe>(MoveTemp(Batch));
        Batch = FDVSEventBatch();
    }
}

const FDVSEventBatch& UDVSSensor::GetLastBatch() const
{
    static const FDVSEventBatch NoBatch;
    return LastBatch.IsValid() ? *LastBatch : NoBatch;
}

void UDVSSensor::CreateGenerator()
{
    Generator = FDVSGeneratorFactory::Create(Config.ProcessingMode);
    PreviousRenderNs = INDEX_NONE;   // a new generator has no reference render
    NotedFailedBatches = 0;          // ...and has lost nothing yet

    if (Generator)
    {
        Config.Validate();
        Generator->Initialize(ImageWidth, ImageHeight, Config);
    }
}

// ============================================================================
// Visualization
// ============================================================================

bool UDVSSensor::NeedsVisualizationBuffer() const
{
    return NeedsVisualizationBuffer(Outputs);
}

bool UDVSSensor::NeedsVisualizationBuffer(const TArray<FDVSOutputConfig>& FrameOutputs) const
{
    // NOTE: bEnableVisualizationRT is the LIVE view's switch, read now: the live view shows the sensor as it is.
    if (bEnableVisualizationRT)
    {
        return true;
    }

    for (const FDVSOutputConfig& Output : FrameOutputs)
    {
        if (Output.IsValid() && Output.OutputType == EDVSOutputType::Visualization)
        {
            return true;
        }
    }

    return false;
}

void UDVSSensor::ProcessCompletedBatches(bool bStopAtCap)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_ProcessCompletedBatches);
    {
        TGuardValue<bool> Gathering(bGatheringBatches, true);   // see bGatheringBatches
        ExportBatchesAwaitingSourceRgb(/*bAtSessionEnd*/ false, bStopAtCap);   // those whose source RGB landed since
        FDVSEventBatch Batch;
        // NOTE: under "drop" (bStopAtCap) a batch is not taken from the generator while the worker is full of steps
        // still computing (HasRoomForStep): it stays there, in order, for a later capture. It counts among the frames
        // taken ahead (CountFramesTakenAhead), so the frames after it are dropped at their capture once that count
        // reaches MaxFramesTakenAhead: the batches left in the generator are bounded, and each keeps its capture-time
        // copy until it is handed over.
        while (HasRoomForStep(bStopAtCap) && Generator->PollResults(Batch))
        {
            ExportOrHoldBatch(MoveTemp(Batch));
        }
    }
    ForgetFramesNoLongerHeld();
}

void UDVSSensor::DrainCapturedData()
{
    // NOT the base drain: ProcessCapturedData SUBMITS a frame to the generator, and a session
    // end must not capture. The in-flight frames live in the generator, not in managed
    // readbacks: wait them out and export each through the per-tick path.
    // FlushPendingEvents stays the discarding flush for shutdown / a generator swap.
    if (!Generator || !Generator->IsInitialized())
    {
        return;
    }

    const int32 Exported = ExportFlushedBatches(/*bAtSessionEnd*/ true);
    NoteGeneratorLosses();   // the flush itself can lose a frame; the session's account is final after this

    if (Exported > 0)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("DVSSensor: '%s' session end exported %d in-flight batch(es); %d left in the generator"),
            *GetSensorName(), Exported, Generator->GetPendingCount());
    }
}

int32 UDVSSensor::ExportFlushedBatches(bool bAtSessionEnd)
{
    // Every source RGB in flight lands (or is given up) first, then the batches held for it go, in order, then
    // what the generator holds.
    TGuardValue<bool> Gathering(bGatheringBatches, true);   // see bGatheringBatches
    LandSourceRgb(/*bWait*/ true, /*bStopAtCap*/ false);
    const int32 Held = ExportBatchesAwaitingSourceRgb(bAtSessionEnd, /*bStopAtCap*/ false);
    TArray<FDVSEventBatch> Batches;
    Generator->FlushAllPending(Batches);
    int32 Exported = 0;
    for (FDVSEventBatch& Batch : Batches)
    {
        // NOTE: no export flush per batch at the session end: its records are emitted at its delivery, and the
        // base's session-end flush of the frame worker empties the export queue before each delivered step.
        if (ExportBatch(MoveTemp(Batch)))
        {
            Pipeline.GetRendezvous().NoteExportedWithoutQueues(1, bAtSessionEnd);
            ++Exported;
        }
    }
    // After the loop: FlushAllPending emptied the generator, and the batches above still needed theirs.
    ForgetFramesNoLongerHeld();
    return Held + Exported;
}

void UDVSSensor::NoteGeneratorLosses()
{
    // A frame the generator lost was counted only in the generator's own stats, and showed in
    // session_stats as `frames_unaccounted` — a loss "no rule saw", when a rule did. It is
    // reported under the generator's own keys (SessionStatsToJson), not the readback queues'.
    // Test: RealisticSensors.DVS.Synchronous.GeneratorDropsAreNamed.
    const FDVSPipelineStats Now = Generator->GetStats();
    const int32 Incomplete = Now.FailedBatches - NotedFailedBatches;
    SessionGeneratorDroppedIncomplete += Incomplete;
    Pipeline.GetRendezvous().NoteLostWithoutQueues(Incomplete);
    NotedFailedBatches = Now.FailedBatches;
}

TSharedRef<FJsonObject> UDVSSensor::SessionStatsToJson(bool bFinal) const
{
    TSharedRef<FJsonObject> Root = Super::SessionStatsToJson(bFinal);
    Root->SetNumberField(TEXT("generator_frames_dropped_incomplete"), static_cast<double>(SessionGeneratorDroppedIncomplete));
    Root->SetNumberField(TEXT("generator_request_limit"), Generator ? Generator->GetMaxRequestsInFlight() : 0);
    // The DVS's own full-queue waits (testbed perf 3d step 7), written always, 0 when none: the generator's (its
    // WaitForRoom: the GPU generator's readbacks, the CPU generator's queue) and the source RGB's in flight, each with
    // its wall time. NOTE: timing-dependent, as the frame worker's waits are.
    Root->SetNumberField(TEXT("generator_waits"), static_cast<double>(SessionGeneratorWaits));
    Root->SetNumberField(TEXT("generator_wait_ms"), SessionGeneratorWaitMs);
    Root->SetNumberField(TEXT("source_rgb_waits"), static_cast<double>(SessionSourceRgbWaits));
    Root->SetNumberField(TEXT("source_rgb_wait_ms"), SessionSourceRgbWaitMs);
    // The source RGB is a channel of the frame (the rendezvous counts a frame exported without it: ExportBatch). It is
    // written whenever a loss was counted; with the source RGB read back asynchronously (Async, a SourceRGB output,
    // no diagnostic log) also when none was, as zeros, so a reader always finds it where a loss could happen.
    const TSharedPtr<FJsonObject>* Channels = nullptr;
    if (Config.IsAsyncReadback() && !Config.bEnableDiagnosticLog && HasSourceRgbOutput(Outputs)
        && Root->TryGetObjectField(TEXT("channels"), Channels) && Channels && Channels->IsValid()
        && !(*Channels)->HasField(SourceRgbChannel))
    {
        TSharedRef<FJsonObject> O = MakeShared<FJsonObject>();
        for (const TCHAR* Key : { TEXT("exported_without"), TEXT("missed"), TEXT("timed_out"), TEXT("copy_failed") })
        {
            O->SetNumberField(Key, 0.0);
        }
        (*Channels)->SetObjectField(SourceRgbChannel, O);
    }
    return Root;
}

void UDVSSensor::OnSessionStatsReset()
{
    SessionGeneratorDroppedIncomplete = 0;
    SessionGeneratorWaits = 0;
    SessionGeneratorWaitMs = 0.0;
    SessionSourceRgbWaits = 0;
    SessionSourceRgbWaitMs = 0.0;
}

bool UDVSSensor::ExportBatch(FDVSEventBatch&& InBatch)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_GatherBatch);
    // The batch is shared read-only from here on: with GetLastBatch, the frame's computing and its event files'
    // deferred encodes. Moved in, never copied.
    const TSharedRef<const FDVSEventBatch, ESPMode::ThreadSafe> Batch =
        MakeShared<const FDVSEventBatch, ESPMode::ThreadSafe>(MoveTemp(InBatch));
    const int64 Frame = Batch->FrameNumber;

    // NOTE: the generator's stats, the last batch (GetLastBatch) and the latency measured against the capture last
    // submitted are game-thread state of the sensor, not the frame's settings: kept here, at the batch's hand-over,
    // where they always were (the frame's records reach the sinks at its delivery, a capture later).
    Stats = Generator->GetStats();
    LastBatch = Batch;
    const int32 LatencyFrames = LastSubmittedFrameNumber >= Frame ? static_cast<int32>(LastSubmittedFrameNumber - Frame) : 0;

    // Whether the frame's source RGB was given up (LandSourceRgb). NOTE: the frame's own outcome, kept on the game
    // thread by the hold/order logic, and consumed here whether or not the frame is exported. Its source RGB's file
    // names are taken at its delivery (DeliverFrameMetadata), after its source RGB step's.
    FReadbackRendezvous::ECompanion RgbLoss = FReadbackRendezvous::ECompanion::Matched;
    const bool bSourceRgbLost = SourceRgbLostFrames.RemoveAndCopyValue(Frame, RgbLoss);

    // The settings the frame was captured with: the DVS's own copy and the base's, both taken: this is the frame's
    // last export step. A frame with either missing is not exported (Error): exported with the settings now, it could
    // go to another frame's sinks, folder or outputs. Tests: RealisticSensors.DVS.CaptureTimeSettings.*.
    FDVSFrameSettings FrameSettings;
    const bool bHaveDvsCopy = CapturedDvsFrameSettings.Take(Frame, FrameSettings);
    FSensorFrameSettings Settings;
    const bool bHaveBaseCopy = Pipeline.TakeFrameSettings(Frame, Settings, /*bKeepSettings*/ false);
    if (bHaveBaseCopy && !bHaveDvsCopy)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("DVSSensor %s: frame %lld has no capture-time DVS settings; not exported"),
            *GetSensorName(), Frame);
    }
    // A frame refused for a missing copy is lost, not exported: the caller does not count it, and its source RGB
    // loss is not counted either (nothing of the frame went out). It once counted as exported.
    // Test: RealisticSensors.DVS.CaptureTimeSettings.NoCopyRefused.
    if (!bHaveDvsCopy || !bHaveBaseCopy)
    {
        PendingSourceRGBFilePaths.Remove(Frame);
        return false;
    }

    // The exported counts (GetDVSStats) are the sensor's game-thread counters.
    if (!Batch->IsEmpty() && FrameSettings.Outputs.ContainsByPredicate(
        [](const FDVSOutputConfig& OutputConfig) { return OutputConfig.IsValid() && OutputConfig.IsEventOutput(); }))
    {
        EventsExported += Batch->Num();
        ++BatchesExported;
    }

    FBatchJob Job;
    Job.Batch = Batch;
    // Timing from the batch: its event window IS the frame's capture interval (ADR-0034)...
    Job.Timing.FrameNumber = Frame;
    Job.Timing.CaptureStartNs = Batch->CaptureStartNs;
    Job.Timing.CaptureEndNs = Batch->CaptureEndNs;
    Job.Timing.IntervalNs = Batch->GetDurationNs();
    Job.Timing.CaptureTransform = Batch->CaptureTransform;
    // ...and the camera the frame was captured with (RecordDvsFrameSettings), for its image records.
    Job.Timing.CameraIntrinsics = FrameSettings.Camera;
    for (const FDVSOutputConfig& OutputConfig : FrameSettings.Outputs)
    {
        if (OutputConfig.IsValid())
        {
            Job.Outputs.Add(OutputConfig);
        }
    }
    Job.BackgroundColor = FrameSettings.BackgroundColor.ToFColor(true);
    Job.PositiveColor = FrameSettings.PositiveColor.ToFColor(true);
    Job.NegativeColor = FrameSettings.NegativeColor.ToFColor(true);
    Job.PaintRaster = Settings.Raster;
    Job.RecordRaster = GetFrameRaster(Job.Timing, Settings);
    // NOTE: whether the visualization is painted, emitted and shown is decided here, from the frame's outputs, the
    // buffer's size and the live view (the switch and the target as they are now: the live view shows the sensor as it
    // is), as the in-tick export decided it; what is painted is the computing's.
    const bool bNeedsVisualization = NeedsVisualizationBuffer(FrameSettings.Outputs);
    Job.bPaint = bNeedsVisualization && VisualizationBufferNum == Job.PaintRaster.X * Job.PaintRaster.Y;
    Job.bHaveVisualization = VisualizationBufferNum != 0;
    Job.bLiveView = bNeedsVisualization && bEnableVisualizationRT && VisualizationRT;
    Job.State = ComputeState;
    Job.Step.Kind = FDVSFrameStep::EKind::Batch;
    Job.Step.FrameNumber = Frame;
    Job.Step.CaptureTransform = Batch->CaptureTransform;
    Job.Step.LatencyFrames = LatencyFrames;
    Job.Step.bSourceRgbLost = bSourceRgbLost;
    Job.Step.Optics = FrameSettings.Optics;

    if (!SubmitFrameStep(Frame, FDVSFrameStep::EKind::Batch, MoveTemp(Settings),
        [Job = MoveTemp(Job)]() mutable { return ComputeBatch(MoveTemp(Job)); }))
    {
        return false;   // the worker refused it (an Error)
    }
    BatchFramesInWorker.Add(Frame);

    // A frame exported without its source RGB: counted here, once (a frame never exported is the generator's loss).
    if (bSourceRgbLost)
    {
        Pipeline.GetRendezvous().NoteExportedWithoutChannel(SourceRgbChannel, RgbLoss);
    }
    return true;
}

FSensorFrameOutput UDVSSensor::ComputeBatch(FBatchJob&& Job)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_ComputeBatch);
    const FDVSEventBatch& Batch = *Job.Batch;
    FSensorFrameOutput Out;
    Out.Timing = Job.Timing;

    // The frame's metadata counts (dvs_stats), the batch's own functions, here rather than at the delivery.
    TSharedRef<FDVSFrameStep, ESPMode::ThreadSafe> Step = MakeShared<FDVSFrameStep, ESPMode::ThreadSafe>(Job.Step);
    Step->EventCount = Batch.Num();
    Step->PositiveEvents = Batch.CountPositive();
    Step->NegativeEvents = Batch.CountNegative();
    Step->PositiveRatio = Batch.GetPositiveRatio();
    Out.Extension = Step;

    // The event visualization with the frame's palette, at the frame's raster. Painted into a new buffer each frame
    // (background, then each event): the same pixels the one buffer repainted in place held, and immutable, so the
    // record and the live view share it with no copy. A frame not painted keeps the last painted one, as that buffer
    // did (FDVSComputeState: carried in frame order, only here).
    if (Job.bPaint)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_PaintVisualization);
        const int32 Num = Job.PaintRaster.X * Job.PaintRaster.Y;
        // From the recycler of whole-picture arrays (testbed perf 4 step 2): the background loop writes every pixel
        // before an event's pixel is written, so nothing of its last user's bytes is left.
        TArray<FColor> Pixels = RS::RecycledArrays::Take<FColor>(Num);
        FColor* Viz = Pixels.GetData();
        const FColor BgColor = Job.BackgroundColor;
        RS::ForEachPixelParallel(Num, [Viz, BgColor](int32 i) { Viz[i] = BgColor; });
        for (const FDVSEvent& E : Batch.Events)
        {
            const int32 Idx = E.Y * Job.PaintRaster.X + E.X;
            if (Idx >= 0 && Idx < Num)
            {
                Viz[Idx] = E.IsPositive() ? Job.PositiveColor : Job.NegativeColor;
            }
        }
        Job.State->LastVisualization = FSensorPayload::MakeLdr(MoveTemp(Pixels));
    }
    const TSharedPtr<const FSensorPayload, ESPMode::ThreadSafe> Visualization = Job.State->LastVisualization;

    // Every output of a batch is a record (RS ADR-0040 steps 3 and 4), in the order of the frame's outputs: each
    // event file (binary, CSV, EVT2) a data record, the event visualization an image record. (The source RGB is its
    // own step, ComputeSourceRgb; the diagnostic log is rows of a table, UpdateDiagnosticLog.)
    for (const FDVSOutputConfig& OutputConfig : Job.Outputs)
    {
        switch (OutputConfig.OutputType)
        {
            case EDVSOutputType::EventsBinary:
            case EDVSOutputType::EventsCSV:
            case EDVSOutputType::EventsEVT2:
                if (!Batch.IsEmpty())
                {
                    Out.Records.Add(MakeEventFileRecord(OutputConfig.OutputType, OutputConfig.Subfolder, Job.Batch.ToSharedRef()));
                }
                break;

            case EDVSOutputType::SourceRGB:
                break;

            case EDVSOutputType::Visualization:
                if (Job.bHaveVisualization && Visualization.IsValid())
                {
                    // NOTE: the three configured colours (background, positive, negative): a palette. Its alpha
                    // is whatever those colours carry; the file sink writes an LDR image opaque.
                    FSensorFrameRecord& Record = Out.Records.Emplace_GetRef(Visualization.ToSharedRef());
                    Record.Channel = OutputConfig.Subfolder;
                    Record.Extension = OutputConfig.GetExtension();
                    Record.Encoding = ESensorPixelEncoding::Bgra8FalseColor;
                    Record.Format = OutputConfig.ImageFormat;
                    Record.Quality = OutputConfig.Quality;
                    Record.Raster = Job.RecordRaster;
                    Record.Camera = Job.Timing.CameraIntrinsics;
                }
                break;
        }
    }

    if (Job.bLiveView)
    {
        Out.Visualization = Visualization;
    }
    return Out;
}

void UDVSSensor::DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles)
{
    const FDVSFrameStep* Step = static_cast<const FDVSFrameStep*>(Output.Extension.Get());
    checkf(Step, TEXT("UDVSSensor: a delivered frame without its step"));
    if (Step->Kind == FDVSFrameStep::EKind::SourceRgb)
    {
        // The source RGB's files, for the frame's metadata, written by its batch's step (delivered after this one).
        if (OutputFiles.Num() > 0)
        {
            PendingSourceRGBFilePaths.Add(Step->FrameNumber, MoveTemp(OutputFiles));
        }
        return;
    }

    // The batch: its frame's metadata lists the source RGB's files first, then its own records' (in emit order).
    BatchFramesInWorker.RemoveSingle(Step->FrameNumber);
    TArray<FString> FrameFiles;
    PendingSourceRGBFilePaths.RemoveAndCopyValue(Step->FrameNumber, FrameFiles);
    FrameFiles.Append(MoveTemp(OutputFiles));
    ExportingFrame = Step;
    ExportFrameMetadata(Output.Timing, FrameFiles);
    ExportingFrame = nullptr;
    // After the batch's export, as the in-tick export forgot after its batches: the frames older than every one still
    // held (a lost frame's file names, kept while this batch was in the worker) go now, not a capture later. Not while
    // batches are being gathered (a delivery made inside a gather, by the frame worker's cap wait or, under "drop", by
    // HasRoomForStep's delivery of finished steps): a batch the generator has handed over and the gather has not yet
    // submitted is held nowhere the forget looks.
    // Test: RealisticSensors.DVS.OnWorker.FileNamesKeptThroughCapWaits.
    if (!bGatheringBatches)
    {
        ForgetFramesNoLongerHeld();
    }
}

void UDVSSensor::ForgetFramesNoLongerHeld()
{
    // What a capture stored for its frame (PendingSourceRGBFilePaths, SourceRgbLostFrames) is consumed by the export of that
    // frame's batch. A frame the generator LOST (NoteGeneratorLosses) never has one, and its
    // entries would stay for good: they go once the generator no longer holds that frame or any
    // older one — every frame below the oldest it still holds has come back or is lost; when it
    // holds none, every frame submitted so far.
    // NOTE: NOT "every frame up to the one just exported": batches do not come back in frame
    // order. An empty-window request (a second capture at the same world time) is ready at once
    // and is handed back while an earlier frame's readback is still in flight; forgetting that
    // earlier frame then left its metadata without its source RGB names and its visualization
    // without its camera.
    // Tests: RealisticSensors.DVS.FrameState.ForgottenWithItsFrame, .LateFrameKeepsItsState.
    int64 OldestHeld = Generator ? Generator->GetOldestPendingFrame() : INDEX_NONE;
    // ...nor a batch held for its source RGB (BatchesAwaitingSourceRgb): it is exported later with these; nor one in
    // the frame worker (BatchFramesInWorker): its delivery takes its source RGB's file names, which its source RGB's
    // delivery, ahead of it, may still have to add.
    for (const FDVSEventBatch& Held : BatchesAwaitingSourceRgb)
    {
        OldestHeld = OldestHeld == INDEX_NONE ? Held.FrameNumber : FMath::Min(OldestHeld, Held.FrameNumber);
    }
    for (const int64 InWorker : BatchFramesInWorker)
    {
        OldestHeld = OldestHeld == INDEX_NONE ? InWorker : FMath::Min(OldestHeld, InWorker);
    }
    const int64 KeepFrom = OldestHeld != INDEX_NONE ? OldestHeld : LastSubmittedFrameNumber + 1;
    auto Forget = [KeepFrom](auto& Map)
    {
        for (auto It = Map.CreateIterator(); It; ++It)
        {
            if (It.Key() < KeepFrom)
            {
                It.RemoveCurrent();
            }
        }
    };
    Forget(PendingSourceRGBFilePaths);
    Forget(SourceRgbLostFrames);
    // NOTE: the frame's capture-time copies (CapturedDvsFrameSettings, the base's) are not forgotten here: a lost
    // frame's source RGB may still land after this, and is emitted with them. Their stores drop a lost frame's
    // entry by capacity (TCapturedFrameStore).
}

// ============================================================================
// Source RGB Readback
// ============================================================================

bool UDVSSensor::ReadHDRPixels(TArray<FLinearColor>& OutPixels)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_ReadHDRPixels);
    if (!RenderTarget)
    {
        return false;
    }

    FTextureRenderTargetResource* Resource = RenderTarget->GameThread_GetRenderTargetResource();
    if (!Resource)
    {
        return false;
    }

    FReadSurfaceDataFlags Flags(RCM_MinMax, CubeFace_MAX);
    return Resource->ReadLinearColorPixels(OutPixels, Flags);
}

// ============================================================================
// Export Methods
// ============================================================================

// The three event files are data records (RS ADR-0040 step 4) with a DEFERRED payload: the
// record is made on the frame worker (ComputeBatch) and emitted at the frame's delivery, on the game thread, with
// the batch shared read-only (no copy of its events anywhere), and the bytes are encoded by the payload's first
// reader — the file sink's queued write, so on the export pool, where these files were always encoded (RS ADR-0041:
// the file's lane, the wait on a full queue, the skip accounting, FlushPendingExports). Another sink in the list
// reads the same bytes; if it reads them first, inside Emit, the encode runs on the game thread once. The bytes are
// the same as before; a record the file sink refuses returns no path, so the frame's output_files does not list it.
// Tests: RealisticSensors.Sink.RecordsFromDVSFrame, RealisticSensors.Export.Queue.DVSEventFilesAreQueued,
// .DVSEventFileSkipIsCounted.
FSensorFrameRecord UDVSSensor::MakeEventFileRecord(EDVSOutputType Type, const FString& Subfolder,
    const TSharedRef<const FDVSEventBatch, ESPMode::ThreadSafe>& Batch)
{
    FSensorPayloadRef Payload = [&Type, &Batch]() -> FSensorPayloadRef
    {
        switch (Type)
        {
            case EDVSOutputType::EventsBinary:
                return FSensorPayload::MakeDeferredBinary([Batch]()
                {
                    return UDVSSensor::EncodeEventsToDvs2(Batch->Events, Batch->FrameNumber, Batch->CaptureStartNs,
                        Batch->CaptureEndNs, Batch->ImageWidth, Batch->ImageHeight);
                });
            case EDVSOutputType::EventsCSV:
                return FSensorPayload::MakeDeferredText([Batch]()
                {
                    FString CSV;
                    CSV.Reserve(Batch->Num() * 30 + 50);
                    CSV += TEXT("x,y,t,p\n");

                    for (const auto& E : Batch->Events)
                    {
                        CSV += FString::Printf(TEXT("%d,%d,%lld,%d\n"), E.X, E.Y, E.TimestampNs, E.Polarity);
                    }

                    return CSV;
                });
            default:
                checkf(Type == EDVSOutputType::EventsEVT2, TEXT("UDVSSensor::MakeEventFileRecord: not an event file type"));
                // EncodeEventsToEvt2 sorts its own copy of the events: made here, on the encoding thread.
                return FSensorPayload::MakeDeferredBinary([Batch]() { return UDVSSensor::EncodeEventsToEvt2(Batch->Events); });
        }
    }();

    FSensorFrameRecord Record(MoveTemp(Payload));
    Record.Channel = Subfolder;
    switch (Type)
    {
        case EDVSOutputType::EventsBinary:
            Record.Extension = TEXT("dvs");
            Record.DataEncoding = ESensorDataEncoding::DvsEventsDvs2;
            break;
        case EDVSOutputType::EventsCSV:
            Record.Extension = TEXT("csv");
            Record.DataEncoding = ESensorDataEncoding::DvsEventsCsv;
            break;
        default:
            Record.Extension = TEXT("evt2");
            Record.DataEncoding = ESensorDataEncoding::DvsEventsEvt2;
            break;
    }
    return Record;
}

TArray<uint8> UDVSSensor::EncodeEventsToDvs2(const TArray<FDVSEvent>& Events, int64 FrameNumber,
    int64 CaptureStartNs, int64 CaptureEndNs, int32 Width, int32 Height)
{
    // DVS2 binary format (README_DVS.md "DVS2 binary layout")
    const int32 NumEvents = Events.Num();
    TArray<uint8> Data;
    Data.SetNumUninitialized(40 + NumEvents * 13);
    uint8* P = Data.GetData();

    // Magic
    P[0] = 'D'; P[1] = 'V'; P[2] = 'S'; P[3] = '2';
    P += 4;

    // Header
    FMemory::Memcpy(P, &FrameNumber, 8); P += 8;
    FMemory::Memcpy(P, &CaptureStartNs, 8); P += 8;
    FMemory::Memcpy(P, &CaptureEndNs, 8); P += 8;
    FMemory::Memcpy(P, &Width, 4); P += 4;
    FMemory::Memcpy(P, &Height, 4); P += 4;
    FMemory::Memcpy(P, &NumEvents, 4); P += 4;

    // Events
    for (const FDVSEvent& E : Events)
    {
        FMemory::Memcpy(P, &E.X, 2); P += 2;
        FMemory::Memcpy(P, &E.Y, 2); P += 2;
        FMemory::Memcpy(P, &E.TimestampNs, 8); P += 8;
        *P++ = E.Polarity;
    }

    return Data;
}

TArray<uint8> UDVSSensor::EncodeEventsToEvt2(TArray<FDVSEvent> Events)
{
    // EVT2 emits a TIME_HIGH word only when the timestamp's high bits change, so it
    // is compact only on time-ordered input. The generator emits events grouped by
    // pixel, which interleaves timestamps and roughly doubles the encoded size
    // (measured: 7.9 vs 4.0 bytes/event on a real 86751-event frame).
    //
    // StableSort, not Sort: events sharing a timestamp keep their original pixel
    // order, so the same batch always encodes to the same bytes. That determinism is
    // what lets DVSEvt2EncoderTests pin the output against the reference encoder in
    // RealisticSensorsForge.
    Events.StableSort([](const FDVSEvent& A, const FDVSEvent& B)
    {
        return A.TimestampNs < B.TimestampNs;
    });

    const int32 NumEvents = Events.Num();
    if (NumEvents == 0)
    {
        return TArray<uint8>();
    }

    // The encoder takes parallel arrays so it can stay free of UE types and be
    // compiled standalone against the reference implementation.
    TArray<uint16> X, Y;
    TArray<int64> T;
    TArray<uint8> P;
    X.SetNumUninitialized(NumEvents);
    Y.SetNumUninitialized(NumEvents);
    T.SetNumUninitialized(NumEvents);
    P.SetNumUninitialized(NumEvents);
    for (int32 i = 0; i < NumEvents; ++i)
    {
        X[i] = Events[i].X;
        Y[i] = Events[i].Y;
        T[i] = Events[i].TimestampNs;
        P[i] = Events[i].Polarity;
    }

    TArray<uint32> Words;
    Words.SetNumUninitialized(DVSEvt2::MaxWords(NumEvents));
    const int32 NumWords = DVSEvt2::Encode(
        X.GetData(), Y.GetData(), T.GetData(), P.GetData(),
        NumEvents, Words.GetData());

    // EVT2 is defined as little-endian 32-bit words; every platform this plugin
    // builds for is little-endian, so the words go out as-is.
    TArray<uint8> Data;
    Data.SetNumUninitialized(NumWords * DVSEvt2::BytesPerWord);
    FMemory::Memcpy(Data.GetData(), Words.GetData(), NumWords * DVSEvt2::BytesPerWord);
    return Data;
}


// ============================================================================
// Diagnostic Log
// ============================================================================

// dvs_diagnostic.csv is a table that grows a row per frame: its rows are Rows records (RS
// ADR-0040 step 5) of the table "DVS diagnostic", and the "files" sink keeps the file — header,
// appending, a retry when a write fails — with the code that keeps the IMU's. This sensor
// writes no file. Tests: RealisticSensors.Sink.RowsFromDVSDiagnostic, .RowsBecomeTheTableFile.
TArray<FSensorRowColumn> UDVSSensor::DiagnosticColumns()
{
    // The columns of dvs_diagnostic.csv, with the text form each always had ("%.8f" for the four
    // statistics, "%.6f" for the thresholds).
    return {
        FSensorRowColumn::Integer(TEXT("frame")),
        FSensorRowColumn::Integer(TEXT("n_pixels")),
        FSensorRowColumn::Float(TEXT("mean_dL"), 8),
        FSensorRowColumn::Float(TEXT("std_dL"), 8),
        FSensorRowColumn::Float(TEXT("min_dL"), 8),
        FSensorRowColumn::Float(TEXT("max_dL"), 8),
        FSensorRowColumn::Float(TEXT("pos_threshold"), 6),
        FSensorRowColumn::Float(TEXT("neg_threshold"), 6),
    };
}

void UDVSSensor::EmitDiagnosticRows(FSensorRows&& Rows, const FSensorTimingInfo* TimingInfo, bool bCloses)
{
    FSensorOutputRecord Record = FSensorOutput::MakeRowsRecord(*this, TimingInfo, ESensorRowTable::DvsDiagnostic,
        TEXT("dvs_diagnostic"), MoveTemp(Rows));
    Record.ExportBasePath = DiagnosticTablePath;   // where the table was opened, not where the sensor points now
    // Every row is written as it comes, as the file always was (one append per frame). While
    // the file cannot be written the file sink keeps the rows — up to the cap — and retries.
    Record.TableFile.FlushEveryRecords = 1;
    Record.TableFile.MaxBufferedRows = DiagnosticMaxBufferedRows;
    Record.bClosesTable = bCloses;
    // The file sink's account of the table, when "files" is in the list: how many rows it had
    // to give up (CloseDiagnosticTable says so).
    if (const FSensorTableAccount* Account = FSensorOutput::Emit(*this, Record).FindTableAccount(FName(RS::FileSinkName)))
    {
        DiagnosticRowsDropped = Account->RowsDropped;
    }
}

void UDVSSensor::OpenDiagnosticTable()
{
    // The table is opened at the export folder the sensor has NOW (the first frame of a
    // capture), with a record that carries no row: the file sink starts the file with its
    // header at once, as this function did when it wrote the file itself (a file with only a
    // header after a capture's first frame).
    DiagnosticTablePath = GetExportBasePath();
    FSensorRows NoRows;
    NoRows.Columns = DiagnosticColumns();
    EmitDiagnosticRows(MoveTemp(NoRows), nullptr, /*bCloses*/ false);

    PrevLogLuminance.Reset();

    UE_LOG(LogRealisticSensors, Log, TEXT("DVSSensor: Diagnostic log -> %s/dvs_diagnostic.csv"), *DiagnosticTablePath);
}

void UDVSSensor::CloseDiagnosticTable()
{
    if (DiagnosticTablePath.IsEmpty())
    {
        return;   // not open
    }
    FSensorRows NoRows;
    NoRows.Columns = DiagnosticColumns();
    EmitDiagnosticRows(MoveTemp(NoRows), nullptr, /*bCloses*/ true);
    if (DiagnosticRowsDropped + DiagnosticRowsRefused > 0)
    {
        // TODO(scope): a lost diagnostic row has no READER. The IMU's losses are in its
        // session_stats (rows_dropped); the DVS has no such key — adding one changes every DVS
        // sensor_config.json — so this Error, once per table, is all there is. The proper
        // version is a `diagnostic_rows_dropped` in the DVS's session_stats.
        UE_LOG(LogRealisticSensors, Error,
            TEXT("DVSSensor: '%s' lost %lld row(s) of %s/dvs_diagnostic.csv: %lld dropped by the file sink (the file could "
                 "not be written), %lld that did not fit the table's columns and were never emitted"),
            *GetSensorName(), DiagnosticRowsDropped + DiagnosticRowsRefused, *DiagnosticTablePath,
            DiagnosticRowsDropped, DiagnosticRowsRefused);
    }
    DiagnosticRowsDropped = 0;
    DiagnosticRowsRefused = 0;
    DiagnosticTablePath.Empty();
}

void UDVSSensor::UpdateDiagnosticLog(const FSensorTimingInfo& TimingInfo, const TArray<FLinearColor>& HDRPixels)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_DVS_DiagnosticLog);
    if (DiagnosticTablePath.IsEmpty())
    {
        // Lazy: by the first captured frame the session export path is
        // assigned, so the CSV lands next to the event outputs as documented.
        OpenDiagnosticTable();
    }

    const int32 NumPixels = ImageWidth * ImageHeight;
    if (HDRPixels.Num() != NumPixels)
    {
        return;
    }

    const bool bIsHDRFormat = RenderTarget
        ? DVSMath::IsHDRFormat(RenderTarget->RenderTargetFormat)
        : true;

    // Compute current frame's log-luminance map.
    // Each pixel its own (parallel chunks: the serial values); the statistics below stay serial, in index order.
    TArray<float> CurrentL;
    CurrentL.SetNumUninitialized(NumPixels);
    {
        const FLinearColor* Src = HDRPixels.GetData();
        float* Dst = CurrentL.GetData();
        const bool bUseLog = Config.bUseLogIntensity;
        const float LogEpsilon = Config.LogEpsilon;
        RS::ForEachPixelParallel(NumPixels, [Src, Dst, bIsHDRFormat, bUseLog, LogEpsilon](int32 i)
        {
            Dst[i] = DVSMath::ComputeLogLuminance(Src[i], bIsHDRFormat, bUseLog, LogEpsilon);
        });
    }

    // First frame has no reference to diff against. Cache and skip the CSV row.
    if (PrevLogLuminance.Num() != NumPixels)
    {
        PrevLogLuminance = MoveTemp(CurrentL);
        return;
    }

    // Per-pixel ΔL statistics. Double-precision accumulation avoids catastrophic
    // cancellation when summing 300k+ small floats.
    double SumDL = 0.0;
    double SumDL2 = 0.0;
    float MinDL = FLT_MAX;
    float MaxDL = -FLT_MAX;
    for (int32 i = 0; i < NumPixels; ++i)
    {
        const float DL = CurrentL[i] - PrevLogLuminance[i];
        SumDL += DL;
        SumDL2 += static_cast<double>(DL) * static_cast<double>(DL);
        MinDL = FMath::Min(MinDL, DL);
        MaxDL = FMath::Max(MaxDL, DL);
    }
    const double InvN = 1.0 / static_cast<double>(NumPixels);
    const double MeanDL = SumDL * InvN;
    const double Variance = FMath::Max(0.0, (SumDL2 * InvN) - (MeanDL * MeanDL));
    const double StdDL = FMath::Sqrt(Variance);

    FSensorRows Rows;
    Rows.Columns = DiagnosticColumns();
    if (Rows.AddRow({
            TimingInfo.FrameNumber, NumPixels,
            MeanDL, StdDL, MinDL, MaxDL,
            Config.PositiveThreshold, Config.NegativeThreshold }))
    {
        EmitDiagnosticRows(MoveTemp(Rows), &TimingInfo, /*bCloses*/ false);
    }
    else
    {
        // The row does not fit the table's columns (AddRow said which): not emitted, and counted
        // with the table's other losses (CloseDiagnosticTable's one Error).
        ++DiagnosticRowsRefused;
    }

    PrevLogLuminance = MoveTemp(CurrentL);
}