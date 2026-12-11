// USemanticSegmentationSensor's core: construction, recommended defaults, the sensor lifecycle and the palette;
// the rest is in SemanticSegmentationInstances.cpp and SemanticSegmentationExport.cpp.

#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_* Insights scopes
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorMetadata.h"
#include "Core/LogCategories.h"
#include "Control/SensorWorldSubsystem.h"   // the world's label readers (RS ADR-0051)
#include "Materials/MaterialInterface.h"
#include "UObject/ConstructorHelpers.h"
#include "Components/MeshComponent.h"
#include "Engine/TextureRenderTarget2D.h"

// ============================================================================
// Construction
// ============================================================================

USemanticSegmentationSensor::USemanticSegmentationSensor()
{
    ApplyRecommendedDefaults();

    // Load default assets from plugin Content (user can override in Details panel)
    static ConstructorHelpers::FObjectFinder<UMaterialInterface> DefaultMaterial(
        TEXT("/RealisticSensors/Materials/MI_SemanticStencil.MI_SemanticStencil"));
    if (DefaultMaterial.Succeeded())
    {
        Config.StencilMaterial = DefaultMaterial.Object;
    }

    // The colours GetClassColor gives before the first start: the default data asset's. Config.PaletteAsset stays empty
    // (it means the world's, RS ADR-0051 decision 2); InitializeSensor builds the colours from the world's asset.
    static ConstructorHelpers::FObjectFinder<USemanticPaletteAsset> DefaultPalette(RS::Labels::DefaultPalettePath);
    if (DefaultPalette.Succeeded())
    {
        DefaultPalette.Object->BuildColorLUT(ClassColorLUT);
    }
}

// ============================================================================
// Recommended Defaults
// ============================================================================

void USemanticSegmentationSensor::ApplyRecommendedDefaults()
{
    Super::ApplyRecommendedDefaults();

    // HDR capture preserves exact stencil values (no sRGB gamma corruption)
    CaptureSource = ESceneCaptureSource::SCS_FinalColorHDR;

    // Disable AA to prevent edge bleeding between class IDs.
    // TAA/FXAA blend neighboring pixels, creating invalid intermediate stencil values.
    ShowFlags.SetTemporalAA(false);
    ShowFlags.SetAntiAliasing(false);

    Outputs.Empty();
    Outputs.Add(FSemanticOutputConfig(true, TEXT("raw"), ESemanticOutputType::ClassID, EImageExportFormat::PNG));
    Outputs.Add(FSemanticOutputConfig(true, TEXT("raw_colorized"), ESemanticOutputType::Colorized, EImageExportFormat::PNG));
    Outputs.Add(FSemanticOutputConfig(true, TEXT("raw_instance"), ESemanticOutputType::InstanceID, EImageExportFormat::PNG));
}

// ============================================================================
// Sensor Lifecycle
// ============================================================================

void USemanticSegmentationSensor::InitializeSensor()
{
    // NOTE: the sensor joins the world's label readers FIRST (JoinWorldLabels: RS ADR-0051), before the base writes
    // sensor_config.json and before any stencil or label is written, so a refused start (another
    // data asset or tag prefix than the world's) has nothing to undo: it ends not initialized, having changed nothing.
    // Tests: RealisticSensors.Labels.Lifetime.*.
    if (!bIsInitialized && !JoinWorldLabels())
    {
        return;
    }

    // Whether this sensor reads the world's instance numbers is decided HERE and nowhere else (RS ADR-0052): a sensor
    // started with instance output off and switched on later never asks for them, at a rescan neither, so it draws
    // at rest with a right class picture, writes no instance_map.json and says instance_output_enabled false. Decided
    // before the base writes sensor_config.json, so its first one says it too.
    // Tests: RealisticSensors.Segmentation.Lookup.SwitchedOnAfterStartStaysAtRestAfterARescan,
    // RealisticSensors.Segmentation.Instances.StartedOffSwitchedOnWritesNoMapAndSaysOff.
    bInstancesAtStart = Config.bEnableInstanceOutput;

    Super::InitializeSensor();

    // Records opened by init are live until a session end closes them (a world session's
    // StopRecording, or a controller's StopCapturing). A sensor driven outside any session
    // (Manual) stays open until ShutdownSensor.
    bSessionRecordsOpen = true;
    bInstanceMapDirty = false;
    WarnedUnlistedClasses.Empty();   // said once per class per start

    BuildColorLUT();
    if (const USemanticPaletteAsset* Palette = WorldLabelPalette())
    {
        Palette->LogDuplicateClassIDs(GetSensorName());   // loud, not refused (testbed 2.1i)
    }
    ApplyStencilMaterial();

    // The world labelled every mesh from its tags when its first reader started (this one, or an earlier one).
    NoteUnlistedClassesOfTheWorld();

    bSaidNoSecondTarget = false;
    bMapOwedAfterRenumbering = false;

    // Instance segmentation setup (must run AFTER auto-labeling)
    if (bInstancesAtStart)
    {
        AssignInstanceIDs();
        ExportInstanceMap();

        // Super::InitializeSensor wrote sensor_config.json before a single instance
        // existed; restate it so its instance/actor counts agree with the map.
        if (CommonSettings.bExportConfigMetadata)
        {
            ExportConfigMetadata();
        }
    }

    // Stencil draws (RS ADR-0052): the second draw's target and its readback queue, made at the start for every sensor
    // started with instances on, used only while the world draws twice (the design's choice 5: at the start, not at the
    // switch, as the swap's target always was).
    if (bInstancesAtStart)
    {
        InstanceRT = NewObject<UTextureRenderTarget2D>(this, TEXT("InstanceRenderTarget"));
        InstanceRT->RenderTargetFormat = ETextureRenderTargetFormat::RTF_RGBA16f;
        InstanceRT->InitAutoFormat(ImageWidth, ImageHeight);
        InstanceRT->UpdateResourceImmediate(true);

        InstanceAsyncReadback = MakeUnique<FSensorAsyncReadback>();
        if (!InstanceAsyncReadback->Initialize(ImageWidth, ImageHeight, ESensorReadbackFormat::Hdr16f))
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SemanticSegmentationSensor: Failed to initialize instance async readback"));
            InstanceAsyncReadback.Reset();
        }
        else
        {
            // A REQUIRED part of a frame drawn twice (the owner's answer to the stage 2 design, question 4): a
            // synchronous flush waits for it the long bound (RequiredFlushTimeoutSeconds), not a companion's short one.
            RegisterManagedReadback(InstanceAsyncReadback.Get());
        }
    }

    // Warn about InstanceID outputs when instance output is disabled
    if (!Config.bEnableInstanceOutput)
    {
        for (const FSemanticOutputConfig& OutputConfig : Outputs)
        {
            if (OutputConfig.bEnabled && OutputConfig.OutputType == ESemanticOutputType::InstanceID)
            {
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("SemanticSegmentationSensor: Output '%s' uses InstanceID but "
                         "Config.bEnableInstanceOutput is false. This output will be skipped. "
                         "Enable instance output or change OutputType."),
                    *OutputConfig.Subfolder);
                bInstanceOutputWarningLogged = true;
                break;
            }
        }
    }

    FramesExported = 0;

    const USemanticPaletteAsset* Palette = WorldLabelPalette();
    FString PaletteName = Palette ? Palette->PaletteName : TEXT("(none)");
    int32 ClassCount = Palette ? Palette->Classes.Num() : 0;

    UE_LOG(LogRealisticSensors, Log,
        TEXT("SemanticSegmentationSensor: Initialized %dx%d HDR, palette='%s' (%d classes)%s"),
        ImageWidth, ImageHeight, *PaletteName, ClassCount,
        Config.bEnableInstanceOutput ?
            *FString::Printf(TEXT(", instance output ON (%d instances, stencil draws)"), InstanceMap.Num()) :
            TEXT(""));
}

void USemanticSegmentationSensor::ApplyStencilMaterial()
{
    PostProcessSettings.WeightedBlendables.Array.Empty();
    AppliedStencilMaterial = Config.StencilMaterial;   // what the renders draw with until the next start

    if (Config.StencilMaterial)
    {
        AddPostProcessingMaterial(Config.StencilMaterial, 1.0f);
        UE_LOG(LogRealisticSensors, Log,
            TEXT("SemanticSegmentationSensor: Using material '%s'"),
            *Config.StencilMaterial->GetName());
    }
    else
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SemanticSegmentationSensor: No StencilMaterial assigned! ")
            TEXT("Create a PP material (CustomStencil.R / 255 -> Emissive Color) ")
            TEXT("or ensure MI_SemanticStencil exists at /RealisticSensors/Materials/"));
    }
}

void USemanticSegmentationSensor::TeardownSensor()
{
    // A sensor that is not started (refused, or never started) writes no file at its shutdown: no final
    // instance_map.json, no sensor_config.json. It holds no claim then, so the release is only for safety.
    // Test: RealisticSensors.Labels.Lifetime.NotStarted.ShutdownWritesNoFile.
    if (!bIsInitialized)
    {
        LeaveWorldLabels();
        return;
    }

    // NOTE: the frames already gathered go out before the final map below, as the in-tick export had emitted them by
    // then: every map write delivers what the frame worker holds first (TryWritePendingMap). Test:
    // RealisticSensors.Segmentation.OnWorker.TeardownDeliversBeforeTheMap.

    // Final export, BEFORE the maps are cleared. Without it every end-of-life field is
    // structurally unwritable. Only while records are OPEN: after a session end the
    // folder's final map is already written and nothing may rewrite it (a sensor torn
    // down at end of play, after stop_recording, would otherwise restamp that map). A sensor that reads instances
    // writes it whatever its live switch says (it keeps its records then too); one that does not writes no map at all.
    // Test: RealisticSensors.Segmentation.Instances.StartedOnSwitchedOffStillWritesItsFinalMap.
    if (bInstancesAtStart && bSessionRecordsOpen)
    {
        CloseSessionRecords();
        ExportInstanceMap();
        if (CommonSettings.bExportConfigMetadata)
        {
            ExportConfigMetadata();   // counts agree with the final map, as at a session end
        }
    }
    else if (PendingMap.IsSet())
    {
        TryWritePendingMap();   // a final map that failed to write: last chance
    }
    if (PendingMap.IsSet())
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SemanticSegmentationSensor: shutting down with %s unwritten after %d failed attempt(s)"),
            *DescribeMap(*PendingMap), MapWriteFailures);
    }
    PendingMap.Reset();
    bInstanceMapDirty = false;
    MapWriteFailures = 0;

    InstanceMap.Empty();
    ActorMap.Empty();
    ActorToActorID.Empty();
    CapturedFrames.Empty();   // the readback queues go with Super's teardown: no frame is left to export
    bInstancesAtStart = false;
    bMapOwedAfterRenumbering = false;

    if (InstanceAsyncReadback)
    {
        UnregisterManagedReadback(InstanceAsyncReadback.Get());
        InstanceAsyncReadback->Shutdown();
        InstanceAsyncReadback.Reset();
    }

    if (InstanceRT)
    {
        InstanceRT->ReleaseResource();
        InstanceRT = nullptr;
    }

    Super::TeardownSensor();

    // However the sensor leaves (ShutdownSensor, EndPlay, a session-fixed change), it stops being one of the world's
    // label readers, last: when it was the last one, every mesh gets its own stencil and custom depth back (RS ADR-0051).
    LeaveWorldLabels();
}

void USemanticSegmentationSensor::LeaveWorldLabels()
{
    if (!bIsWorldLabelReader)
    {
        return;
    }
    if (USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr)
    {
        Subsystem->RemoveLabelReader(this);
    }
    bIsWorldLabelReader = false;
}

USemanticPaletteAsset* USemanticSegmentationSensor::WorldLabelPalette() const
{
    return USensorWorldSubsystem::ResolveLabelPalette(this);
}

uint8 USemanticSegmentationSensor::LabelClassOf(const UMeshComponent* Mesh)
{
    const UWorld* World = Mesh ? Mesh->GetWorld() : nullptr;
    const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    return Subsystem ? Subsystem->ClassOfMesh(Mesh) : 0;
}

bool USemanticSegmentationSensor::JoinWorldLabels()
{
    const ERsLabelReaderUse Use = Config.bEnableInstanceOutput ? ERsLabelReaderUse::Instances : ERsLabelReaderUse::ClassOnly;
    USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    FString Refusal;
    if (Subsystem && !Subsystem->AddLabelReader(this, Use, Config.PaletteAsset, Config.AutoLabelTagPrefix, Refusal))
    {
        return false;   // the world logged the Error (ADR-0051's wording for an asset or prefix)
    }
    bIsWorldLabelReader = Subsystem != nullptr;
    bRecordedEnableInstanceOutput = Config.bEnableInstanceOutput;
    return true;
}

void USemanticSegmentationSensor::GatherReadbackSlots(TArray<FCameraReadbackSlot>& Out) const
{
    if (IsAsyncReadbackEnabled())
    {
        Out.Add(FCameraReadbackSlot{AsyncReadback.Get(), TEXT("class"), true});
    }
    // The second draw's queue, listed only while the world draws twice for this sensor (RS ADR-0052): in a world drawn
    // once the sensor's session_stats has no "instance" queue block (only listed slots get one). Each frame says
    // whether it was drawn twice (MakeSecondDrawSlot), so the slot list a frame was captured with no longer matters.
    // NOTE: no warm-up any more (the swap's first instance render was discarded): nothing swaps a material, so frame 0
    // writes its instance picture, and the class channel never had one (its stencil material's shaders are completed
    // at init, UCameraSensorBase::AddPostProcessingMaterial: frame 0 bit-identical to frame 1 on M1, 2026-09-26).
    if (InstanceRT && InstanceAsyncReadback && InstanceAsyncReadback->IsInitialized() && DrawsTwiceNow())
    {
        Out.Add(MakeSecondDrawSlot(InstanceAsyncReadback.Get()));
    }
}

bool USemanticSegmentationSensor::DrawsTwiceNow() const
{
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    // NOTE: not the live instance switch: a frame drawn twice is still in flight after the switch goes off, and its
    // second picture is a required part of it. An instance reader is a sensor started with instance output on.
    return bIsInitialized && Subsystem && Subsystem->IsInstanceReader(this) && Subsystem->InstanceDraws() == 2;
}

bool USemanticSegmentationSensor::FrameDrawsTwice(int64 Frame) const
{
    const FSegCapturedFrame* Entry = CapturedFrames.Find(Frame);
    return Entry && Entry->Settings.InstanceDraws == 2;
}

FCameraReadbackSlot USemanticSegmentationSensor::MakeSecondDrawSlot(IReadbackRendezvousQueue* Queue) const
{
    // C1 of the stage 2 design: a frame knows which pictures it expects. A frame drawn once has no second picture, and
    // the rendezvous neither waits for it nor counts it missed (no LOST DATA line for data that was not lost).
    // Test: RealisticSensors.Segmentation.Lookup.OneDrawFrameInFlightAtTheSwitchIsExported.
    FCameraReadbackSlot Slot{Queue, TEXT("instance"), /*bRequired*/ true};
    Slot.IsPartOfFrame = [this](int64 Frame) { return FrameDrawsTwice(Frame); };
    return Slot;
}

void USemanticSegmentationSensor::OnRecordingSessionStarted()
{
    // No driver opens a session on a sensor it did not start; a hand call on one that is not started writes nothing.
    // Test: RealisticSensors.Labels.Lifetime.NotStarted.SessionHooksWriteNoFile.
    if (!bIsInitialized)
    {
        return;
    }
    bRecordedEnableInstanceOutput = Config.bEnableInstanceOutput;   // before the base restates sensor_config.json
    Super::OnRecordingSessionStarted();
    bSessionRecordsOpen = true;
    bMapOwedAfterRenumbering = false;   // this start writes the map with the numbers its frames are drawn with

    if (!bInstancesAtStart)
    {
        return;   // it reads no instances: no instance_map.json, whatever its live switch says (RS ADR-0052)
    }

    // A previous session's final map that never landed: one last attempt at its own file;
    // then it is superseded — also when this session writes the very same path (a restart
    // into the same folder), where it would otherwise be replaced silently.
    // NOTE: this last attempt runs microseconds after the Ended failure, so a lock that clears within
    // the retry interval still loses the previous folder's FINAL map. Only after a write already failed.
    if (PendingMap.IsSet() && PendingMap->ExportBasePath != GetExportBasePath())
    {
        TryWritePendingMap();
    }
    if (PendingMap.IsSet())
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SemanticSegmentationSensor: %s was never written (%d failed attempt(s)); "
                 "superseded by a new session"),
            *DescribeMap(*PendingMap), MapWriteFailures);
        PendingMap.Reset();
    }
    MapWriteFailures = 0;
    NextMapWriteRetry_s = 0.0;

    // A session that took over an initialized sensor never re-runs InitializeSensor, so
    // this is the only place its folder gets a map (observed: a takeover of
    // S12_Radiometry's BP auto-record session left the map in the auto-record folder only).
    //
    // TODO(scope): a seg sensor CREATED mid-session over a path the session already wrote
    // (same class, same actor: one sensor folder) restates the map with only its own
    // records — the earlier sensor's are overwritten. The IMU appends in that case
    // (ResolveFirstWrite); the map has no merge.
    RebaseRecordsToSession();
    ExportInstanceMap();

    // The reroute already re-emitted sensor_config.json — with the PRE-rebase counts.
    if (CommonSettings.bExportConfigMetadata)
    {
        ExportConfigMetadata();
    }
}

void USemanticSegmentationSensor::OnRecordingSessionEnded()
{
    if (!bIsInitialized)
    {
        return;   // as OnRecordingSessionStarted: a sensor not started writes no final map
    }
    bRecordedEnableInstanceOutput = Config.bEnableInstanceOutput;
    Super::OnRecordingSessionEnded();

    // The export path still points at the ending session and the frame counter still
    // holds its final count: this is the session's final map. Before this hook existed,
    // nothing wrote one on stop — the file kept its last event-time state, every period
    // still open. A sensor that reads instances writes it whatever its live switch says (RS ADR-0052).
    if (bInstancesAtStart && bSessionRecordsOpen)
    {
        CloseSessionRecords();
        ExportInstanceMap();
        if (PendingMap.IsSet())
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SemanticSegmentationSensor: session ended with %s unwritten after %d failed "
                     "attempt(s); the final map is kept and retried"),
                *DescribeMap(*PendingMap), MapWriteFailures);
        }

        // sensor_config.json's counts were the session's OPENING counts; the pair a
        // consumer finds in the closed folder must agree.
        if (CommonSettings.bExportConfigMetadata)
        {
            ExportConfigMetadata();
        }
    }

    // Until the next session starts, events update the records in memory only (the next
    // start restates or prunes them); the folder just closed is never rewritten.
    bSessionRecordsOpen = false;
    bInstanceMapDirty = false;
}

bool USemanticSegmentationSensor::HasTickFlush() const
{
    // True in exactly one case: a World-mode sensor in a world that HAS a USensorWorldSubsystem
    // (every game world), which flushes its members every tick, recording or not
    // (USensorWorldSubsystem's tick -> FSensorCaptureDriver::Tick).
    // False otherwise: Manual; World mode in a world with no subsystem (nothing would flush it);
    // and Group — a USensorController's component tick does flush its initialized members, but a
    // Group sensor keeps writing at once (see the caller: the tick flush was not widened on its own).
    // Test: RealisticSensors.Segmentation.TickFlushFollowsOwner.
    return FSensorInterfaceUtils::FindOwnerByMode(this).World != nullptr;
}

void USemanticSegmentationSensor::FlushDeferredMetadata()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_FlushDeferredMetadata);
    Super::FlushDeferredMetadata();

    // A failing write is retried at most once per interval, however often this runs.
    if (MapWriteFailures > 0 && RS::RetryNowSeconds() < NextMapWriteRetry_s)
    {
        return;
    }

    if (bInstanceMapDirty && bSessionRecordsOpen)
    {
        ExportInstanceMap();
    }
    else if (PendingMap.IsSet())
    {
        TryWritePendingMap();
    }
}

void USemanticSegmentationSensor::MarkInstanceMapDirty()
{
    // Between a session end and the next start the records change in memory only.
    if (!bSessionRecordsOpen)
    {
        return;
    }
    bInstanceMapDirty = true;

    // Not world-driven: the world subsystem will not flush this sensor. A Group sensor's
    // controller does, once per tick — but only while that controller ticks (it has begun
    // play), and a Manual sensor has no flusher at all. Write now rather than depend on it.
    // DEBT: lifecycle dispatch now reaches Group / Manual sensors, so K tagged spawns or tracked
    // destroys in one tick cause K synchronous rewrites of instance_map.json here.
    // The proper version batches through the world subsystem's per-tick flush for
    // every sensor of the world's list (WorldSensors), not only the ones it drives — AND flushes before the sensor's own
    // capture: the world's global capture does that for its sensors and a controller's capture
    // for its own (FSensorCaptureDriver::Capture, CaptureNow included), but a Manual sensor's
    // direct PerformCapture has no such point, so deferring alone could put a frame on disk
    // before the map it is decoded against. That is why widening the tick flush was not done on
    // its own.
    if (!HasTickFlush())
    {
        FlushDeferredMetadata();
    }
}

void USemanticSegmentationSensor::CloseSessionRecords()
{
    const int64 EndFrame = GetRecordingFrameNumber();

    // An actor that stopped resolving without a destroy notification (e.g. unloaded with
    // its level) cannot be told apart from one still there — say so, never report it as
    // present to the end. Its true end is unknown; EndFrame is only an upper bound.
    for (auto It = ActorToActorID.CreateIterator(); It; ++It)
    {
        if (It.Key().IsValid())
        {
            continue;
        }
        FSegActorInfo* Info = ActorMap.Find(It.Value());
        if (Info && Info->bActive && Info->Periods.Num() > 0)
        {
            Info->Periods.Last().EndFrame = EndFrame;
            Info->Periods.Last().EndReason = TEXT("unresolved");
            Info->bActive = false;
        }
        It.RemoveCurrent();
    }

    for (TPair<uint32, FSegActorInfo>& Pair : ActorMap)
    {
        FSegActorInfo& ActorInfo = Pair.Value;
        if (ActorInfo.bActive && ActorInfo.Periods.Num() > 0)
        {
            // Ran to completion: closed by the recording ending, not by an event.
            // EndReason stays empty so a consumer can tell "still there when we
            // stopped" from "destroyed" or "untagged". bActive stays true — the actor
            // is still in the world, and the next session reopens it.
            ActorInfo.Periods.Last().EndFrame = EndFrame;
        }
    }
}

void USemanticSegmentationSensor::RebaseRecordsToSession()
{
    // A session's map describes THAT session, in its own frame numbering. The session's driver
    // (the world recorder's or a controller's FSensorCaptureDriver::BeginSession) resets its frame
    // counter before it opens the session in its sensors, so the recording frame
    // number here is the new session's first frame. Every frame number carried over from
    // the previous session would point at the wrong frames of this one.
    //
    //  - Still-live actors are live from the new session's first frame: one open period,
    //    and registration, pose and geometry as of that frame — the same record an actor
    //    present at InitializeSensor gets. actor_id and instance IDs are the world's as the
    //    session starts: at a QUIET start (no other session in the world, no
    //    reader's frame in flight, no reader writing outside a session) the world has just
    //    dispatched its pending spawns and numbered them again from 1 in name order, and this
    //    sensor rebuilt its records from them
    //    (USensorWorldSubsystem::NumberInstancesAgainAtSessionStart, RS ADR-0052 decision
    //    12), so a recording's ids depend only on what is in the scene at its start;
    //    otherwise they are KEPT from the previous session.
    //  - Records closed in the previous session (destroyed, untagged) and records whose
    //    actor or component no longer resolves never exist in this one: dropped. Within a
    //    numbering the ID counters are not rewound, so a dropped ID is never handed out
    //    again by registration; a full Rescan() (AssignInstanceIDs) or a quiet start
    //    restarts them, and rebuilds every record with them. An untagged actor re-tagged
    //    later registers afresh.
    const int64 SessionStart = GetRecordingFrameNumber();
    // The world forgets the same numbers (RS ADR-0051), so a retag of an actor dropped here is numbered afresh, as this
    // sensor's own counter did.
    if (USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr)
    {
        Subsystem->RebaseInstanceNumbers(this);
    }

    TMap<uint32, AActor*> LiveActors;
    for (auto It = ActorToActorID.CreateIterator(); It; ++It)
    {
        AActor* Actor = It.Key().Get();
        const FSegActorInfo* Info = ActorMap.Find(It.Value());
        if (!Actor || !Info || !Info->bActive)
        {
            It.RemoveCurrent();
            continue;
        }
        LiveActors.Add(It.Value(), Actor);
    }

    for (auto It = ActorMap.CreateIterator(); It; ++It)
    {
        FSegActorInfo& ActorInfo = It.Value();
        AActor* const* ActorPtr = LiveActors.Find(ActorInfo.ActorID);
        AActor* Actor = ActorPtr ? *ActorPtr : nullptr;

        // Geometry as of the new session's start. An instance whose component is
        // gone would describe nothing in this session's rasters: drop it.
        if (Actor && ActorInfo.bActive)
        {
            // The name as of the new session's start, like the pose and the geometry: an actor
            // retagged between sessions is in THIS session's map under the name its tags say now —
            // the one TrackedActors writes for it, recorded in the world's ledger with this session
            // (RegisteredName). It kept the previous session's name, so a retagged duplicate stayed
            // a duplicate in the map while the report read clean.
            // NOTE: within a session the name read here, at a registration or at a reactivation
            // (ReactivateActorInstances) stands; a tag changed while the actor stays registered is not
            // read again until the next session starts.
            // NOTE: only a session that takes over THIS sensor's records reads the name again. A
            // Manual sensor, or one a controller drives, keeps its registration-time name across a
            // WORLD session start, until its own next session or initialization; the world's ledger
            // holds the name it wrote (a later name of the same actor is the report's `renamed`).
            // Test: RealisticSensors.Names.Report.RetagBetweenSessionsRenamesTheSegmentationRecord.
            ActorInfo.ActorName = RegisteredName(Actor);

            const FTransform ActorTransform = Actor->GetActorTransform();
            ActorInfo.InitialTransform = ActorTransform;
            FVector Origin, Extent;
            Actor->GetActorBounds(false, Origin, Extent);
            ActorInfo.BoundingBoxExtent = Extent;
            ActorInfo.BoundingBoxLocal = FSensorExportUtils::GetActorLocalBounds(Actor);

            TArray<UMeshComponent*> Meshes;
            Actor->GetComponents<UMeshComponent>(Meshes);

            for (int32 i = ActorInfo.InstanceIDs.Num() - 1; i >= 0; --i)
            {
                const uint32 InstanceID = ActorInfo.InstanceIDs[i];
                FInstanceInfo* Info = InstanceMap.Find(InstanceID);
                if (!Info)
                {
                    ActorInfo.WornIDs.Remove(InstanceID);
                    ActorInfo.InstanceIDs.RemoveAt(i);
                    continue;
                }
                Info->RegisteredFrame = SessionStart;
                UMeshComponent* const* Mesh = Meshes.FindByPredicate(
                    [Info](const UMeshComponent* M) { return M && M->GetName() == Info->ComponentName; });
                if (!Mesh)
                {
                    InstanceMap.Remove(InstanceID);
                    ActorInfo.WornIDs.Remove(InstanceID);
                    ActorInfo.InstanceIDs.RemoveAt(i);
                    continue;
                }
                Info->BoundingBoxLocal = (*Mesh)->CalcBounds(FTransform::Identity).GetBox();
                Info->RelativeTransform = (*Mesh)->GetComponentTransform().GetRelativeTransform(ActorTransform);
            }
        }

        if (!Actor || !ActorInfo.bActive || ActorInfo.InstanceIDs.Num() == 0)
        {
            for (const uint32 InstanceID : ActorInfo.InstanceIDs)
            {
                InstanceMap.Remove(InstanceID);
            }
            if (Actor)
            {
                ActorToActorID.Remove(Actor);
            }
            It.RemoveCurrent();
            continue;
        }

        ActorInfo.RegisteredFrame = SessionStart;
        ActorInfo.Periods.Reset();
        FSegActorPeriod Period;
        Period.StartFrame = SessionStart;
        ActorInfo.Periods.Add(Period);
    }
}

ETextureRenderTargetFormat USemanticSegmentationSensor::GetRenderTargetFormat() const
{
    // NOTE: for a sensor with instances by stencil draws the sensor's own render target holds the LOW BYTE of each
    // pixel's instance number, not its class (RS ADR-0052): the class is looked up from the number after the readback.
    // A host that shows or samples this target directly sees numbers; the class picture is the exported one. A
    // class-only sensor's target holds the class, as before.
    // NOTE: since the stencil material writes the two-draw depth token (RS ADR-0052 decision 15), green and blue of this
    // target (and of InstanceRT) hold the token, not copies of red, for every sensor, one draw or two: a host that shows
    // the raw target sees green and blue where it saw near-black grey. The plugin's ASensorDisplay shows the raw target by
    // default; its Visualization source shows the class picture.
    return ETextureRenderTargetFormat::RTF_RGBA16f;
}

void USemanticSegmentationSensor::OnRenderTargetCreated()
{
}

// ============================================================================
// Palette & Color LUT
// ============================================================================

void USemanticSegmentationSensor::BuildColorLUT()
{
    if (const USemanticPaletteAsset* Palette = WorldLabelPalette())
    {
        Palette->BuildColorLUT(ClassColorLUT);
    }
    else
    {
        for (int32 i = 0; i < 256; i++)
        {
            ClassColorLUT[i] = FColor(0, 0, 0, 255);
        }
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SemanticSegmentationSensor: its world labels with no data asset (USensorWorldSubsystem::LabelPalette). ")
            TEXT("Colorized output will be black. ClassID output is unaffected."));
    }
}

FColor USemanticSegmentationSensor::GetClassColor(uint8 ClassID) const
{
    return ClassColorLUT[ClassID];
}
