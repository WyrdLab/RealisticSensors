#include "CameraSensors/CameraSensorBase.h"
#include "Core/SensorOutput.h"
#include "Control/SensorController.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorMetadata.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "Materials/MaterialInterface.h"
#include "Materials/Material.h"
#include "TextureResource.h"
#include "Misc/Paths.h"
#include "HAL/PlatformTime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Dom/JsonObject.h"
#include "Core/LogCategories.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"   // FlushRenderingCommands - synchronous capture
#if WITH_EDITOR
#include "Control/SensorWorldSubsystem.h"   // bWaitForShadersAtRecordingStart (RS ADR-0053)
#endif

// ============================================================================
// Construction / Destruction
// ============================================================================

UCameraSensorBase::UCameraSensorBase()
{
    bCaptureEveryFrame = false;
    bCaptureOnMovement = false;

    PrimaryComponentTick.bCanEverTick = false;
    PrimaryComponentTick.bStartWithTickEnabled = false;

    ApplyRecommendedDefaults();
}

UCameraSensorBase::~UCameraSensorBase()
{
}

// ============================================================================
// Recommended Defaults
// ============================================================================

void UCameraSensorBase::SetRecommendedDefaults()
{
    // NOTE: refused WHOLE mid-session (testbed 2.1i review): refusing only the raster left the
    // rest applied — outputs, capture source, show flags, a DVS's ProcessingMode / ReadbackMode
    // past SetConfig's refusal — under a running session, while the Error said nothing was applied.
    FString RecordedBy;
    if (FSensorInterfaceUtils::IsInRunningSession(this, RecordedBy))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("'%s': SetRecommendedDefaults refused: %s is recording the sensor -- reset it between sessions; nothing was applied"),
            *GetSensorName(), *RecordedBy);
        return;
    }
    ApplyRecommendedDefaults();
    // The raster last, through the one path for it: written directly, an initialized sensor kept
    // its old-size render target while DescribeCamera and sensor_config.json stated the new one.
    // Last, so a Manual sensor rebuilt in place is rebuilt with the other defaults already in.
    SetResolution(640, 480);
}

void UCameraSensorBase::ApplyRecommendedDefaults()
{

    ShowFlags.SetVignette(false);

    bUsingLumen = true;
}

// ============================================================================
// UActorComponent Interface
// ============================================================================

void UCameraSensorBase::BeginPlay()
{
    Super::BeginPlay();
    FSensorInterfaceUtils::RegisterSensorWithControllers(this);
}

void UCameraSensorBase::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    FSensorInterfaceUtils::UnregisterSensorFromControllers(this);

    if (bIsInitialized)
    {
        ShutdownSensor();
    }

    CachedParentGroupComponent.Reset();

    Super::EndPlay(EndPlayReason);
}

void UCameraSensorBase::OnAttachmentChanged()
{
    Super::OnAttachmentChanged();
    bParentCacheDirty = true;
}

#if WITH_EDITOR
void UCameraSensorBase::PreEditChange(FProperty* PropertyAboutToChange)
{
    Super::PreEditChange(PropertyAboutToChange);
    SessionFixedEdit.Begin(this, PropertyAboutToChange);
}

void UCameraSensorBase::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
    Super::PostEditChangeProperty(PropertyChangedEvent);

    FName PropertyName = PropertyChangedEvent.Property ?
        PropertyChangedEvent.Property->GetFName() : NAME_None;

    // The editor has written the field already: the one path does the rest, and a refused value is
    // put back (CanEditChange keeps the field read-only while a running session records the sensor;
    // an edit from outside the Details panel, or a value out of range, still reaches here).
    SessionFixedEdit.End(this, PropertyChangedEvent.MemberProperty);

    if (PropertyName == GET_MEMBER_NAME_CHECKED(UCameraSensorBase, bEnableVisualizationRT))
    {
        if (bIsInitialized)
        {
            if (bEnableVisualizationRT && SupportsVisualization())
            {
                CreateVisualizationRT();
            }
            else
            {
                ReleaseVisualizationRT();
            }
        }
    }

    if (PropertyName == GET_MEMBER_NAME_CHECKED(UCameraSensorBase, bUsingLumen))
    {
        if (bIsInitialized)
        {
            ApplyLumenSettings();
        }
    }
}

bool UCameraSensorBase::CanEditChange(const FProperty* InProperty) const
{
    if (!Super::CanEditChange(InProperty))
    {
        return false;
    }
    FString RecordedBy;
    return !(GetSessionFixedRange(InProperty).IsSet()
        && FSensorInterfaceUtils::IsInRunningSession(const_cast<UCameraSensorBase*>(this), RecordedBy));
}
#endif

TOptional<FInt32Interval> UCameraSensorBase::GetSessionFixedRange(const FProperty* Property) const
{
    // The UPROPERTY clamps: a 0-size target is a fatal engine check at init.
    if (Property && Property->GetOwnerStruct() == UCameraSensorBase::StaticClass()
        && (Property->GetFName() == GET_MEMBER_NAME_CHECKED(UCameraSensorBase, ImageWidth)
            || Property->GetFName() == GET_MEMBER_NAME_CHECKED(UCameraSensorBase, ImageHeight)))
    {
        return FInt32Interval(1, 8192);
    }
    return {};
}

// ============================================================================
// Control Mode
// ============================================================================

void UCameraSensorBase::SetControlMode(ESensorControlMode NewMode)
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
            TEXT("CameraSensorBase"), *GetSensorName(), *RecordedBy);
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
        TEXT("CameraSensorBase: '%s' changed control mode to %s"),
        *GetSensorName(), *UEnum::GetValueAsString(NewMode));
}

USensorController* UCameraSensorBase::GetTargetController() const
{
    return FSensorInterfaceUtils::GetTargetController(CommonSettings, GetOwner());
}

// ============================================================================
// ISensorInterface - Lifecycle
// ============================================================================

void UCameraSensorBase::InitializeSensor()
{
    if (bIsInitialized)
    {
        return;
    }

    CurrentFrameNumber = 0;
    CaptureStats.Reset();
    LastTimingInfo = FSensorTimingInfo();

    ApplyLumenSettings();

    if (bThermalUsesDistanceFieldShadows)
    {
        VerifyDistanceFieldSupport();
    }

    CreateRenderTarget();

    if (bEnableVisualizationRT && SupportsVisualization())
    {
        CreateVisualizationRT();
    }

    // Every camera sensor has the base readback queue (it holds no GPU resource until a readback
    // is enqueued). Whether a capture FILLS it is the sensor class's decision, not a setting:
    // EnqueuesBaseReadback().
    InitializeAsyncReadback();

    // A class decision: the sensor's frames are computed off the game thread (perf 3d). One worker for the life of
    // the component (EnsureFrameWorker says why its cap is what it is).
    EnsureFrameWorker();

    bFirstCapture = true;   // a re-initialized sensor starts a new session: frame 0 again
    bIsInitialized = true;
    SessionWarmup = ComputeWarmup();
    ResetRendezvousSession();

    if (CommonSettings.bExportConfigMetadata)
    {
        ExportConfigMetadata();
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("CameraSensorBase: Initialized '%s' %dx%d %s, CaptureSource=%d"),
        *GetSensorName(), ImageWidth, ImageHeight,
        bIsHDR ? TEXT("HDR") : TEXT("LDR"),
        static_cast<int32>(CaptureSource));

    // One Warning when the world holds packed objects, which no sensor of this plugin can label (Core/PackedWorld.h).
    // A thermal sensor's mode is settled before it calls this init (UThermalSensor::ApplyBranchLaunchSwitch).
    RS::PackedWorld::WarnIfPacked(GetWorld(), GetPackedWorldKind(), GetSensorName());

#if WITH_EDITOR
    // THE EARLY ASK (RS ADR-0053, decision 1): a sensor that cuts the camera on every render asks the engine to build
    // every missing shader of every material in the world, in the background, and does not wait, so a recording that
    // starts later finds the work done. Its first frame still asks again and waits (PerformCapture; material-mode
    // thermal after its material swap, MakesFirstFrameShaderRoundsItself): the ask covers
    // only meshes registered now, and the sensor's own materials can appear after this point (thermal asked for 18 to
    // 266 more jobs at its first frame in the testbed's probe records, 2026-11-24).
    // NOTE: the cost, from the testbed's probe records (2026-11-24, editor build), of the ENGINE's call alone, before
    // the ask had its own walk (RS ADR-0053, decision 9): on a large outdoor scene the first ask of a launch took 0.85
    // to 1.14 s of game-thread time with nothing missing; on the testbed's S12 and S09 about 130 ms. The game-thread
    // time of this ask with the walk is NOT measured on any scene (the testbed's records, 2026-11-24). Both walk every
    // primitive in the world, so the cost grows with the scene, not with the sensor. What it buys, with the walk, on
    // that large scene (the testbed's records, 2026-11-24): in the four launches after the first after the build that
    // were recorded with the wait on (two of the partly labelled variant, one with a material-mode thermal sensor, one
    // of the whole scene), the log holds no line of the first-frame step: this ask's work was built before that frame.
    // Test: RealisticSensors.CameraSensor.FirstFrameShaders.EarlyAskOnlyForASensorThatCuts.
    if (CutsCameraOnEveryRender())
    {
        GetFirstFrameShaderCalls().Ask();
    }
#endif
}

#if WITH_EDITOR
RS::FirstFrameShaders::FEngineCalls UCameraSensorBase::GetFirstFrameShaderCalls() const
{
    return RS::FirstFrameShaders::EngineCallsFor(GetWorld());
}

void UCameraSensorBase::MakeFirstFrameShaderRoundsIfPending(const FSensorTimingInfo& TimingInfo)
{
    // THE ROUNDS (RS ADR-0053, decision 2): the editor builds a material's shaders the first time something draws
    // with it, and until they arrive draws the mesh with the engine's default material (opaque, no cut-outs, no
    // wind). A sensor that cuts the camera on every render draws wind-moved and masked meshes with shaders nothing
    // else in the process uses, so its first frame was the first use, drawn wrong, and looked like data. Before the
    // first capture of every recording: "ask, wait" until an ask finds nothing (or, with the world's switch off, one
    // ask and a Warning when work remains).
    // Per sensor, not once for the world: each sensor that cuts asks, and the second one's ask usually finds nothing
    // (no line); kept so, as thermal's own materials appear after its start (RS ADR-0053). A capture outside any
    // recording (a sensor driven directly) makes the rounds once after the sensor's init, and its lines say so.
    // NOTE: the cost, from the testbed's probe records (2026-11-24, editor build), with the ENGINE's call alone as the
    // ask: on a large outdoor scene the first wait of a machine took 9.7 s for 853 shader jobs (10.8 s with the ask),
    // later launches about 0.18 s; on the testbed's S12 and S09 69 ms or less. The owner accepted the first-time freeze;
    // the switch is the way out. Run before every frame instead it cost about 1 ms a frame on that scene, so it runs at a
    // recording's first frame only. With the ask's own walk (decision 9), which asks for more (the whole shader map of
    // every instance's parent): S12 66.5 ms and S09 949.0 ms for the rounds of the map's own thermal sensor (ask, wait and
    // ask; one golden launch each, 2026-11-24), measured before decision 11; on its build, 85ac9724, the same two golden
    // launches 33.5 ms (S12) and 43.3 ms (S09), one run each.
    // NOTE: with the walk on the large outdoor scene (the testbed's records, 2026-11-24, editor build; a fixed engine
    // step, 1024x1024, a segmentation sensor and a stencil-mode thermal sensor on the partly labelled variant): the
    // first launch after the build, one sensor's first ask found 6 material shader maps being built, one round,
    // 4,220 ms, on a shader cache the probe had partly filled (an empty shader cache is NOT measured with the walk);
    // in the four later launches recorded with the wait on (two of the partly labelled variant, one with a
    // material-mode thermal sensor, one of the whole scene) the log holds no line of the rounds: the early ask's work
    // was built before the first frame.
    // Frame 0 of the first recording of a launch right in 3 of 3 launches with the wait on (the labelled pixels an
    // unlabelled wind-moved mesh used to hide are there; wrong on the build without the fix the same day), and in 4 of
    // 4 with it off (two with 10 s of idle between the sensors' start and the first frame, two with none; the wait-off
    // line, no Warning). A material-mode thermal sensor beside a segmentation sensor: no wait at its first frame (one
    // launch; whether its frame 0 was right is not measured, no reference). Every mesh labelled (1,089 labelled meshes,
    // every frame drawn twice): the exported pictures, points, labels and TrackedActors equal a recording made before
    // the fix on 45 of 45 frames (the instance picture on 44 of 45: one pixel that differs run to run), and the
    // two-draw mismatch count is 0. NOT measured: play-in-editor; a packaged build.
    // NOTE: the wait is wall-clock time inside one tick. Where world time follows the wall clock the NEXT tick's delta
    // holds it, so a session that captures every tick records frame 1 onward at a world time (and a thermal time,
    // which advances by each tick's world delta) later by the wait than without it, up to the engine's limit on one
    // tick's world delta (AWorldSettings::MaxUndilatedFrameTime, 0.4 s by default), and a fixed-timestep session on
    // such a world can drop the steps the wait spans (FSensorCaptureCadence: timesteps_skipped). From the cadence's
    // rule, not measured: written for thermal's earlier shader step, whose wait sat at the same point of a recording's
    // first capture (RS ADR-0053, decision 10). Where time is stepped (an engine run at a fixed step, an external clock,
    // a world the caller steps between manual captures) nothing moves. Ref: AWorldSettings::FixupDeltaSeconds
    // (Engine/Private/WorldSettings.cpp).
    // Tests: RealisticSensors.CameraSensor.FirstFrameShaders.*.
    if (!bShadersBeforeFirstFramePending)
    {
        return;
    }
    bShadersBeforeFirstFramePending = false;
    MakeFirstFrameShaderRoundsFor(TimingInfo, FString());
}

void UCameraSensorBase::MakeFirstFrameShaderRoundsFor(const FSensorTimingInfo& TimingInfo, const FString& ForWhat)
{
    if (!CutsCameraOnEveryRender())
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_FirstFrameShaders);
    const USensorWorldSubsystem* WorldSubsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    const bool bWait = WorldSubsystem ? WorldSubsystem->bWaitForShadersAtRecordingStart : true;
    FString RecordedBy;
    const bool bInRecording = FSensorInterfaceUtils::IsInRunningSession(this, RecordedBy);
    const FString Name = ForWhat.IsEmpty() ? GetSensorName() : FString::Printf(TEXT("%s (%s)"), *GetSensorName(), *ForWhat);
    RS::FirstFrameShaders::RunAtRecordingStart(Name, TimingInfo.FrameNumber, bWait, bInRecording,
        GetFirstFrameShaderCalls());
}
#endif

void UCameraSensorBase::TeardownSensor()
{
    if (!bIsInitialized)
    {
        return;
    }

    // Frames already handed to the frame worker were exported, as far as the rendezvous and the old in-tick export
    // are concerned: they go out now, under the identity their capture recorded, before anything they could still
    // need goes (the live view's target below), and before the export queue is flushed, so their files are on disk
    // when this returns. A session that held the sensor delivered its own frames when it ended (ShutdownSensor
    // closes it first): what is left here was captured outside any session. Test:
    // RealisticSensors.CameraSensor.RgbOnWorker.TeardownDelivers.
    FlushFrameWorker();

    FSensorExportUtils::FlushPendingExports(5.0f);

    // NOTE: a session's in-flight tail was drained by OnRecordingSessionEnded before this.
    // TeardownSensor runs only through ISensorInterface::ShutdownSensor, which first closes a
    // running session that still holds the sensor (the rule, and why there: its NOTE); every other
    // end of a session — StopRecording, StopCapturing, an unregister — closes it too. What is
    // discarded here was captured outside any session (a Manual sensor driven directly).
    ShutdownAsyncReadback();
    CapturedFrameSettings.Empty();   // their frames went with the queues

    if (RenderTarget)
    {
        RenderTarget->ReleaseResource();
        RenderTarget = nullptr;
    }

    ReleaseVisualizationRT();

    bIsInitialized = false;

    UE_LOG(LogRealisticSensors, Log,
        TEXT("CameraSensorBase: Shutdown '%s' after %lld frames"),
        *GetSensorName(), CurrentFrameNumber);
}

bool UCameraSensorBase::PerformCapture(const FSensorTimingInfo& TimingInfo)
{
    // Reset FIRST: an early return below must not leave the previous capture's flush time standing.
    LastReadbackFlushMs = 0.0;

    if (!bIsInitialized)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("CameraSensorBase: Cannot capture - not initialized"));
        return false;
    }

    if (!RenderTarget)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("CameraSensorBase: Cannot capture - no render target"));
        return false;
    }

    if (bFirstCapture)
    {
        bFirstCapture = false;
        // NOTE: the first capture of a session drains the render thread, in EVERY mode, and then
        // proceeds: frame 0 is recorded whether or not the session is synchronous. The hazard a
        // first-tick capture demonstrably has is a render target whose RHI resource does not exist
        // yet (the frame-0 enqueue miss, "TextureRHI is invalid for frame 0"); the
        // flush guarantees it. The free-running path used to skip this frame instead (reason never
        // recorded), so every FixedTimestep camera stream began at frame 1.
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_FirstCaptureFlush);
        FlushRenderingCommands();
    }

#if WITH_EDITOR
    // THE ROUNDS (RS ADR-0053, decision 2), before the first capture of every recording: the NOTEs at
    // MakeFirstFrameShaderRoundsIfPending. Its own flag, not bFirstCapture: bFirstCapture is set where the frame counter
    // starts (an init, SetFrameCounter: every session start sets one of them), the rounds' flag where a recording
    // begins for the sensor (ResetRendezvousSession: an init, a session start, a reroute), which is also an initialized
    // sensor joining a running session (FSensorCaptureDriver::AddSensor opens the session on it and leaves its counter).
    // Where both fall on one capture, the rounds run after the flush above.
    // Tests: RealisticSensors.CameraSensor.FirstFrameShaders.OncePerRecording, .AgainForASensorThatJoinsARunningRecording.
    // NOTE: on a capture that did not flush (such a join's first) the rounds run without that flush. Inferred
    // from the engine source, not run on a GPU: it does not matter to them, as the ask and the wait are game-thread
    // calls, and the ask syncs with the render thread itself where it updates materials (UE 5.8 MaterialInterface.cpp:963,
    // FMaterialUpdateContext with SyncWithRenderingThread). The probe ran them after the flush only.
    // The ask and the wait are inside this capture's own cost (the driver's per-sensor cost_ms in FrameCosts).
    // A sensor that makes them itself, later in its passes (material-mode thermal, after its swap: RS ADR-0053,
    // decision 10), is skipped here, so they are not made twice.
    if (!MakesFirstFrameShaderRoundsItself())
    {
        MakeFirstFrameShaderRoundsIfPending(TimingInfo);
    }
#endif

    double StartTime = FPlatformTime::Seconds();

    // Every file this capture submits — a room-making export, the frames exported below, written
    // by the file sink from this sensor's records — is this sensor's in the session's account
    // (session_stats `files_skipped`, RS ADR-0041).
    FScopedExportAccount ExportScope(Rendezvous.GetExportAccount());

    // The frames the worker finished since this sensor's last capture go to the sinks first, in frame order, before
    // this tick's rendezvous gathers more: a frame computed off the game thread reaches the sinks one capture after
    // its gather (testbed perf 3d, decision 6). Test: RealisticSensors.CameraSensor.RgbOnWorker.DeliveredInOrder.
    CollectFinishedFrames();

    LastTimingInfo = TimingInfo;
    CurrentFrameNumber = TimingInfo.FrameNumber;

    FSensorTimingInfo CaptureTimingInfo = TimingInfo;
    CaptureTimingInfo.CaptureTransform = GetComponentTransform();
    // The camera, like the pose, is the frame's AT CAPTURE: the frame is exported ticks later, and
    // configure_sensor may have changed the FOV, the projection or the raster by then.
    // Test: RealisticSensors.CameraSensor.RecordCarriesCaptureTimeIntrinsics.
    CaptureTimingInfo.CameraIntrinsics = DescribeCamera();

    // Room for this frame in every queue first: a full queue exports what is ready, then
    // loses a WHOLE frame rather than let the enqueue drop one part of it.
    Rendezvous.BeginTick();
    WithReadbackSlots([this, &CaptureTimingInfo](TArrayView<const FReadbackQueueSlot> Slots)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_MakeRoomForEnqueue);
        Rendezvous.MakeRoomForEnqueue(Slots,
            [this, &CaptureTimingInfo](int64 Frame, TArrayView<const FReadbackRendezvous::ECompanion> PerSlot)
            {
                return ExportDecidedFrame(Frame, PerSlot, CaptureTimingInfo);
            });
    });

    // This frame's capture-time state, snapshotted AFTER the room-making export above (which
    // may restore an older frame's state) — see PrepareCapture. RecordFrameSettings first: what the
    // frame's export reads of the sensor (its record identity, sink list, raster, metadata switch, and a
    // sensor's own: the RGB Outputs, segmentation's tables and settings), so a setting changed while the
    // frame is in flight reaches only the frames captured after it.
    // Tests: RealisticSensors.CameraSensor.CaptureTimeSettings.*.
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_PrepareCapture);
        RecordFrameSettings(CaptureTimingInfo.FrameNumber);
        PrepareCapture(CaptureTimingInfo);
    }

    // Every pass of this frame is rendered and enqueued first (subclasses add
    // theirs by overriding CapturePasses), so the drain below covers all of them.
    RendersThisCapture = 0;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_CapturePasses);
        CapturePasses(CaptureTimingInfo);
    }

    if (CaptureTimingInfo.bSynchronous)
    {
        // The caller expects this frame out of THIS call (world Manual capture: its files
        // on disk when the capture returns; a controller with bSynchronousCapture: exported
        // in this tick), and nothing may tick this sensor again before then: block until the
        // readbacks are retrievable, so ProcessCapturedData polls data instead of an empty queue.
        TRACE_CPUPROFILER_EVENT_SCOPE(CameraSensor_FlushManagedReadbacks);
        const double FlushStart = FPlatformTime::Seconds();
        FlushManagedReadbacks();
        LastReadbackFlushMs = (FPlatformTime::Seconds() - FlushStart) * 1000.0;
    }

    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_ProcessCapturedData);
        ProcessCapturedData(CaptureTimingInfo);
    }

    if (CaptureTimingInfo.bSynchronous)
    {
        // A synchronous capture is delivered inside the call: what the rendezvous just gathered is computed and
        // emitted before it returns (the world's Manual capture then waits for its files). Test:
        // RealisticSensors.CameraSensor.RgbOnWorker.SynchronousDeliversInside.
        FlushFrameWorker();
    }

    float ProcessingTimeMs = static_cast<float>((FPlatformTime::Seconds() - StartTime) * 1000.0);
    UpdateStats(ProcessingTimeMs);

    OnCaptureComplete.Broadcast(this, CurrentFrameNumber);

    return true;
}

void UCameraSensorBase::CapturePasses(const FSensorTimingInfo& CaptureTimingInfo)
{
    // FIXME: for a sensor that keeps a view state and does not cut (CutsCameraOnEveryRender is
    // false: RGB and depth with bUsingLumen — the class default — and optical flow always)
    // this render is culled by the occlusion results of the PREVIOUS capture, so after the host
    // moves, surfaces that were hidden from the old pose are missing for a few frames. MEASURED
    // 2026-10-05 on a large outdoor map (Manual captures; hold, move, hold): a class-default depth
    // sensor against a bUsingLumen = false depth sensor (no view state) at the same pose in the
    // same frame differed on 121 to 5803 pixels of 640x480 in the first frame after a move of 2
    // to 28 m, 15 to 2743 in the second, up to 697 in the third, none from the fourth; mostly
    // instanced foliage (its cluster culling lags a frame behind the primitive's), up to 414 m.
    // The proper version has to decide, per sensor, what a cut may throw away: for RGB the Lumen,
    // temporal-AA and exposure history the image is made of (a cut every capture is a different
    // image, and the references are recorded without a view state); for depth nothing in the
    // image (what a cut costs it is not measured; for the sensors that cut, no change was
    // measurable); for optical flow see UOpticalFlowSensor::CutsCameraOnEveryRender. The cube
    // sensor renders through its own components and has its own FIXME.
    RenderCapturePass();

    if (EnqueuesBaseReadback())
    {
        EnqueueAsyncReadback(CaptureTimingInfo);
    }
}

void UCameraSensorBase::RenderCapturePass()
{
    // NOTE: a scene capture that keeps a view state (bAlwaysPersistRenderingState: Lumen, GDF
    // shadows, or a post-process material's image — ApplyLumenSettings) is culled by the occlusion
    // queries that view state's PREVIOUS render issued. For a capture's first render that is the
    // previous CAPTURE: another pose, another moment. Two things were MEASURED on a large outdoor
    // map (Manual captures; hold, move, hold; occlusion queries on):
    //  - thermal material mode, 2026-10-05: the first frame after a move of 2 to 28 m differed
    //    from the next three — identical to each other — on up to 173 pixels by up to 21 K (a
    //    road's pixels with the landscape's emissivity) while the material-id channel was right:
    //    that pass is the capture's SECOND render and reads the queries the first one issued from
    //    the new pose. Stencil mode, one render a capture, 2026-10-07: 56 to 807 pixels against a
    //    twin sensor made to cut, in the first frame after a move; none in the frames after it.
    //  - dual-pass segmentation, 2026-10-07: 852 to 2653 pixels of the class image against such a
    //    twin in EVERY frame, moving or not (foliage classed, the rest of the scene not). Its
    //    second render draws the labeled components only, so an unlabeled primitive's query is two
    //    renders old when the class pass comes round again, and the engine reads back one render
    //    (ReadBackLagTolerance = NumBufferedFrames). With no result to read it calls a primitive
    //    occluded unless it was PROVEN visible within PrimitiveProbablyVisibleTime — and a
    //    primitive's history starts unproven (LastProvenVisibleTime 0), so an unlabeled primitive
    //    was culled from its SECOND class pass on. (One that does get proven — the engine does
    //    that for bounds crossing the near plane — is stamped again by every pass and stays.)
    //    The class pass drew no other unlabeled geometry, and labeled objects showed through
    //    whatever stood in front of them.
    // A camera cut makes the engine ignore the queries the view holds for this one render
    // (everything in the frustum is drawn); it still issues this render's. With the first render
    // of each capture a cut (the rule until 2026-11-20): 0 pixels on every move for thermal bar
    // single vegetation pixels that also differ between settled frames, and the class sensors
    // equal their twins.
    // THE RULE: a sensor that asks (CutsCameraOnEveryRender) sends EVERY render of its capture as
    // a cut, so no render of it culls on results another render issued; every other sensor never
    // cuts. Until 2026-11-20 only a capture's first render was cut, and a second render culled on
    // the results the first had just issued. Since then a two-draw segmentation capture's second
    // draw is a cut too, so the two bytes of a number come from pictures made under the same
    // conditions (RS ADR-0052, decision 9), and since 2026-11-23 so is thermal's material-id
    // render, so the id picture and the temperature picture are (RS ADR-0023). Every render of
    // every sensor that asked was then a cut, and the first-render condition and the per-render
    // request that served it were deleted (2026-11-23; a refactor, no behaviour change).
    // What else a cut does, every render: fade-in/out of primitives crossing a cull distance is
    // snapped (bDisableDistanceBasedFadeTransitions), the temporal-LOD origins that instanced
    // meshes pick their LOD from are set to this pose instead of trailing the last ones, and the
    // previous-view info, temporal-AA and Lumen histories restart. For the sensors that ask
    // that is the same intent — the image is a function of this pose — but it is why an
    // instanced-foliage pixel can differ from an older capture's away from any occlusion edge.
    // Ref: FSceneRenderer::PrepareViewStatePrevFrameViewInfo ("detect conditions where we should
    // reset occlusion queries": View.bCameraCut sets bIgnoreExistingQueries and
    // bDisableDistanceBasedFadeTransitions; the engine's own reset needs a move over 100 m or 45
    // degrees, or 8 s without a render — BaseEngine.ini CameraTranslationThreshold,
    // CameraRotationThreshold, PrimitiveProbablyVisibleTime), FGPUOcclusionPacket::
    // OcclusionCullPrimitive ("If there's no occlusion query for the primitive ...", and the
    // LastProvenVisibleTime stamp under it) and FGPUOcclusion's ReadBackLagTolerance, all
    // Renderer/Private/SceneVisibility.cpp; FPrimitiveOcclusionHistory's constructor and
    // GetQueryForReading (Renderer/Private/SceneViewOcclusionHistory.h);
    // FTemporalLODState::UpdateTemporalLODTransition (Engine/Private/SceneManagement.cpp).
    // Tests: RealisticSensors.CameraSensor.FirstRenderCut.* (cuts equal renders for the sensors
    // that ask: one a capture for stencil-mode thermal, material-mode thermal without its
    // material-id pass and a one-draw segmentation capture; two for material-mode thermal with
    // that pass and for a two-draw segmentation capture; none for the sensors that do not ask;
    // none left pending). The pixels are proven by a rendered hold / move / hold capture.
    ++RendersThisCapture;
    if (CutsCameraOnEveryRender())
    {
        bCameraCutThisFrame = true;
    }
    // Counted where the render is sent, so the count is of renders that WENT OUT as a cut.
    CameraCutRenders += bCameraCutThisFrame ? 1 : 0;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_CaptureScene);
        CaptureScene();
    }
    // The capture that consumes the flag clears it (FScene::UpdateSceneCaptureContents,
    // Renderer/Private/SceneCaptureRendering.cpp); a scene that renders nothing (-nullrhi) does
    // not, and a cut must never be left pending on the component for a later render to pick up.
    bCameraCutThisFrame = false;
}

void UCameraSensorBase::FlushManagedReadbacks()
{
    for (FSensorAsyncReadback* Readback : ManagedReadbacks)
    {
        if (Readback)
        {
            // A companion costs a channel, not the frame: short bound (see the NOTE there).
            Readback->FlushPending(Readback->IsCompanion() ? FSensorAsyncReadback::CompanionFlushTimeoutSeconds
                                                           : FSensorAsyncReadback::RequiredFlushTimeoutSeconds);
        }
    }
}

void UCameraSensorBase::GatherReadbackSlots(TArray<FCameraReadbackSlot>& Out) const
{
    if (EnqueuesBaseReadback() && AsyncReadback && AsyncReadback->IsInitialized())
    {
        Out.Add(FCameraReadbackSlot{AsyncReadback.Get(), TEXT("image"), true});
    }
}

bool UCameraSensorBase::HoldsUndeliveredFrame()
{
    if (FrameWorker && FrameWorker->NumInFlight() > 0)
    {
        return true;
    }
    TArray<FCameraReadbackSlot> Slots;
    GatherReadbackSlots(Slots);
    TArray<FReadbackEntrySnapshot> Entries;
    for (const FCameraReadbackSlot& Slot : Slots)
    {
        if (Slot.Queue)
        {
            Slot.Queue->Snapshot(Entries);
            if (Entries.Num() > 0)
            {
                return true;
            }
        }
    }
    return false;
}

void UCameraSensorBase::WithReadbackSlots(TFunctionRef<void(TArrayView<const FReadbackQueueSlot>)> Fn)
{
    TArray<FCameraReadbackSlot> Cam;
    GatherReadbackSlots(Cam);
    TArray<FReadbackQueueSlot, TInlineAllocator<8>> Slots;
    for (const FCameraReadbackSlot& C : Cam)
    {
        if (C.Queue)
        {
            Slots.Add(FReadbackQueueSlot{C.Queue, C.Name, C.bRequired, C.IsPartOfFrame});
        }
    }
    CurrentSlotNames.Reset();
    for (const FReadbackQueueSlot& S : Slots) { CurrentSlotNames.Add(S.Name); }
    Fn(Slots);
}

FReadbackRendezvous::EExportResult UCameraSensorBase::ExportDecidedFrame(int64 Frame,
    TArrayView<const FReadbackRendezvous::ECompanion> PerSlot, const FSensorTimingInfo& TimingInfo)
{
    using EExportResult = FReadbackRendezvous::EExportResult;
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_ExportReadbackFrame);
    FReadbackFrame F;
    F.Frame = Frame;
    F.TimingInfo = TimingInfo;
    // NOTE: CurrentSlotNames is the rendezvous's slot list of THIS tick (WithReadbackSlots), read on the
    // game thread with the queues it names.
    F.SlotNames.Append(CurrentSlotNames);
    F.PerSlot.Append(PerSlot.GetData(), PerSlot.Num());

    if (FrameWorker)
    {
        // The session's backlog policy "drop" (testbed perf 3d decision 4, RS ADR-0049 decision 6;
        // ESensorBacklogPolicy): a worker with no room would make this gather WAIT (SubmitFrameCompute). Instead the
        // WHOLE frame is dropped here, before anything of it is polled or computed: its landed readbacks, the required
        // ones (segmentation's second draw among them) and every companion (thermal's material-id pass), are discarded by the rendezvous right after this
        // returns, as it discards a frame it drops whole (RS ADR-0035), and the frame is counted as dropped by the
        // policy, never as exported, refused or lost. Its number is not reused, and its capture-time copies are
        // released now (ReleaseFrameSettings), so drops never push another frame's copy out of a store. "Full" is
        // judged after the frames that have FINISHED are delivered (MakeFrameWorkerRoom): a drop only where "wait"
        // would have blocked. A synchronous capture, the session-end drain (bSynchronous) and a capture outside a
        // session (Wait) never drop. The DVS, whose frames are not the rendezvous's, decides at its capture instead
        // (UDVSSensor::DropsFrameByPolicy), with the same room test and release. Tests:
        // RealisticSensors.BacklogPolicy.Drop.*.
        if (SessionBacklogPolicy == ESensorBacklogPolicy::Drop && !TimingInfo.bSynchronous && !MakeFrameWorkerRoom(1))
        {
            ReleaseFrameSettings(Frame);
            UE_LOG(LogRealisticSensors, Verbose,
                TEXT("CameraSensorBase %s: frame %lld dropped whole by the session's backlog policy \"drop\" (its frame "
                     "worker holds %d frame(s), its cap)"), *GetSensorName(), Frame, FrameWorker->NumInFlight());
            return EExportResult::DroppedByPolicy;
        }
        // NOTE: the frame is counted as exported here, at its gather, as it was when it was written in this tick:
        // every gathered frame is delivered before the session's stats are final (OnRecordingSessionEnded), so the
        // session's numbers are the in-tick export's.
        return GatherAndSubmitFrame(F) ? EExportResult::Exported : EExportResult::Refused;
    }

    // A refused frame (no capture-time settings, or the sensor's own copy missing) is lost, not exported: the
    // rendezvous counts it so (frames_unaccounted, the LOST DATA line). It once counted as exported and complete.
    // Test: RealisticSensors.CameraSensor.RefusedFrameIsLost.*.
    bool bExported = false;
    const bool bHadSettings = ExportWithCapturedSettings(Frame, [this, &F, &bExported]() { bExported = ExportReadbackFrame(F); });
    return bHadSettings && bExported ? EExportResult::Exported : EExportResult::Refused;
}

bool UCameraSensorBase::ExportWithCapturedSettings(int64 Frame, TFunctionRef<void()> Export, bool bKeepSettings)
{
    // The frame's capture-time settings, for the length of its export (GetFrameSettings). A frame with none is
    // not exported: built from the sensor now, its records could go to another sink list, folder or outputs
    // than it was captured under, without a word — and once the per-pixel work runs on a worker, that read of
    // the live sensor is a data race. Tests: RealisticSensors.CameraSensor.CaptureTimeSettings.NoCopyRefused,
    // RealisticSensors.DVS.CaptureTimeSettings.NoCopyRefused.
    // NOTE: production can reach it. The store keeps the latest 2 x MaxPendingRequests captures (every
    // capture records, even one whose enqueue was refused), so a frame still queued after that many later
    // captures has lost its entry. A Manual caller that repeats a frame number while the earlier capture of
    // it is queued replaces the entry instead: that frame exports with the later capture's settings.
    FCameraFrameSettings Settings;
    if (!TakeFrameSettings(Frame, Settings, bKeepSettings))
    {
        return false;
    }
    ExportWithFrameSettings(Settings, Export);
    return true;
}

bool UCameraSensorBase::TakeFrameSettings(int64 Frame, FCameraFrameSettings& Out, bool bKeepSettings)
{
    bool bHeld = false;
    if (bKeepSettings)
    {
        const FCameraFrameSettings* Kept = CapturedFrameSettings.Find(Frame);
        bHeld = Kept != nullptr;
        if (Kept)
        {
            Out = *Kept;   // a copy: the entry stays for the frame's later export step
        }
    }
    else
    {
        bHeld = CapturedFrameSettings.Take(Frame, Out);
    }
    if (!bHeld)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("CameraSensorBase %s: frame %lld has no capture-time settings; not exported "
                 "(exported with the settings now, it could go to another frame's sinks, folder or outputs)"),
            *GetSensorName(), Frame);
    }
    return bHeld;
}

void UCameraSensorBase::ExportWithFrameSettings(FCameraFrameSettings& Settings, TFunctionRef<void()> Export)
{
    TOptional<FCameraFrameSettings> Outer = MoveTemp(ExportFrameSettings);
    ExportFrameSettings.Emplace(MoveTemp(Settings));
    Export();
    Settings = MoveTemp(ExportFrameSettings.GetValue());
    ExportFrameSettings = MoveTemp(Outer);
}

// ============================================================================
// The frame worker (perf 3d, RS ADR-0049): gather on the game thread, compute off it, deliver on it a capture later
// ============================================================================

bool UCameraSensorBase::GatherFrame(const FReadbackFrame& Frame, FCameraFrameCompute& OutCompute)
{
    UE_LOG(LogRealisticSensors, Error,
        TEXT("CameraSensorBase %s: computes its frames on the frame worker but gathers none (GatherFrame not "
             "overridden); frame %lld not exported"), *GetSensorName(), Frame.Frame);
    return false;
}

bool UCameraSensorBase::GatherAndSubmitFrame(const FReadbackFrame& Frame)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_GatherFrame);
    // NOTE: the collect step of the one pipeline every sensor on the frame worker shares (RS ADR-0049 decision 1): on
    // the game thread, the frame's capture-time settings taken (a frame with none is refused: decision 3), the
    // sensor's own gather (its raw polls and copies), then the computing handed over. A new sensor writes GatherFrame
    // and its computing, never its own threading.
    FCameraFrameSettings Settings;
    if (!TakeFrameSettings(Frame.Frame, Settings, /*bKeepSettings*/ false))
    {
        return false;
    }

    // The gather reads the frame's settings as its in-tick export did (IsFrameHDR, GetFrameRaster); the settings
    // then travel with the frame, so its delivery emits with them and never with the sensor's now.
    FCameraFrameCompute Compute;
    bool bGathered = false;
    ExportWithFrameSettings(Settings, [this, &Frame, &Compute, &bGathered]() { bGathered = GatherFrame(Frame, Compute); });
    if (!bGathered)
    {
        return false;   // refused: the sensor logged why
    }
    if (!Compute)
    {
        return true;    // nothing landed for it: nothing to compute, counted as exported as it always was
    }
    return SubmitFrameCompute(Frame.Frame, MoveTemp(Settings), MoveTemp(Compute));
}

bool UCameraSensorBase::EnsureFrameWorker()
{
    // A class decision: the sensor's frames are computed off the game thread (perf 3d). One worker for the life of
    // the component, its cap the readback queues' depth (FSensorAsyncReadback::MaxPendingRequests, 8 computings): a
    // sensor whose frames come through the rendezvous hands over one computing per frame, so the worker holds no more
    // frames than its readback queues did. The DVS hands over two per frame (its source RGB, then its batch), so for it
    // the cap is four frames' steps. NOTE: chosen, not measured: a cap that bounds memory as the queues did.
    if (!FrameWorker && ComputesFramesOnWorker())
    {
        FrameWorker = MakeUnique<TSensorFrameWorker<FCameraFrameOutput>>(FSensorAsyncReadback::MaxPendingRequests);
    }
    return FrameWorker.IsValid();
}

bool UCameraSensorBase::SubmitFrameCompute(int64 Frame, FCameraFrameSettings&& Settings, FCameraFrameCompute&& Compute)
{
    if (!EnsureFrameWorker())
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("CameraSensorBase %s: frame %lld was handed to a frame worker, but the sensor computes its frames on the "
                 "game thread; not exported"), *GetSensorName(), Frame);
        return false;
    }

    // At the cap: wait. The oldest frame is delivered, the capture slows, nothing is lost; counted (GetFrameWorkerWaitStats,
    // session_stats frame_worker_waits / frame_worker_wait_ms). It waits under either backlog policy: a computing that
    // reaches here belongs to a frame already taken, and "drop" drops a frame whole BEFORE it is taken (the
    // rendezvous's gather, ExportDecidedFrame; the DVS at its capture), never a part of one.
    // Test: RealisticSensors.CameraSensor.RgbOnWorker.CapWaitLosesNothing.
    if (!FrameWorker->HasRoom())
    {
        FScopedExportAccount ExportScope(Rendezvous.GetExportAccount());
        FrameWorker->WaitForOldest([this](int64, FCameraFrameOutput&& Output) { DeliverFrame(MoveTemp(Output)); });
    }
    return FrameWorker->Submit(Frame,
        [Compute = MoveTemp(Compute), Settings = MoveTemp(Settings)]() mutable
        {
            FCameraFrameOutput Output = Compute();
            Output.Settings = MoveTemp(Settings);
            return Output;
        });
}

bool UCameraSensorBase::MakeFrameWorkerRoom(int32 Computings)
{
    if (!FrameWorker)
    {
        return true;
    }
    auto HasRoomFor = [this, Computings]() { return FrameWorker->GetMaxInFlight() - FrameWorker->NumInFlight() >= Computings; };
    if (!HasRoomFor())
    {
        CollectFinishedFrames();   // never waits: only what has finished is delivered
    }
    return HasRoomFor();
}

void UCameraSensorBase::ReleaseFrameSettings(int64 Frame)
{
    FCameraFrameSettings Released;
    CapturedFrameSettings.Take(Frame, Released);
}

void UCameraSensorBase::DeliverFrame(FCameraFrameOutput&& Output)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_DeliverFrame);
    // NOTE: the emits (the sinks, FSensorOutput's session counts), the live view and the metadata are game-thread
    // state: they run here, never on the worker (RS ADR-0049 decision 1: the ROS sink is game-thread only, and an
    // export submitted off the game thread to a full queue is skipped at once, ADR-0041). In the order the in-tick
    // export ran them: records, live view, metadata (DeliverFrameMetadata), then what the sensor did after them
    // (OnFrameDelivered).
    ExportWithFrameSettings(Output.Settings, [this, &Output]()
    {
        TArray<FString> OutputFiles;
        for (const FCameraFrameRecord& Record : Output.Records)
        {
            FString File = EmitFrameRecord(Output.Timing, Record);
            if (!File.IsEmpty())
            {
                OutputFiles.Add(MoveTemp(File));
            }
        }
        // NOTE: the live view as it is now (the switch, the target): cleared since the gather, it stops updating.
        if (Output.Visualization.IsValid() && bEnableVisualizationRT)
        {
            UploadVisualizationPayload(Output.Visualization.ToSharedRef());
        }
        DeliverFrameMetadata(Output, MoveTemp(OutputFiles));
        OnFrameDelivered(Output);
    });
}

void UCameraSensorBase::DeliverFrameMetadata(const FCameraFrameOutput& Output, TArray<FString>&& OutputFiles)
{
    ExportFrameMetadata(Output.Timing, OutputFiles);
}

void UCameraSensorBase::CollectFinishedFrames()
{
    if (!FrameWorker || FrameWorker->NumInFlight() == 0)
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_CollectFrames);
    FScopedExportAccount ExportScope(Rendezvous.GetExportAccount());   // the frames' files are this sensor's
    FrameWorker->Collect([this](int64, FCameraFrameOutput&& Output) { DeliverFrame(MoveTemp(Output)); });
}

void UCameraSensorBase::FlushFrameWorker(bool bRoomPerFrame)
{
    if (!FrameWorker || FrameWorker->NumInFlight() == 0)
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_FlushFrameWorker);
    FScopedExportAccount ExportScope(Rendezvous.GetExportAccount());   // the frames' files are this sensor's
    FrameWorker->Flush([this, bRoomPerFrame](int64, FCameraFrameOutput&& Output)
    {
        if (bRoomPerFrame)
        {
            FSensorExportUtils::FlushPendingExports(5.0f);   // room for this frame (the drain's NOTE)
        }
        DeliverFrame(MoveTemp(Output));
    });
}

FString UCameraSensorBase::EmitFrameRecord(const FSensorTimingInfo& TimingInfo, const FCameraFrameRecord& Record)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_EmitImage);
    const FCameraFrameSettings* Settings = GetFrameSettings();
    if (!Settings)
    {
        return FString();
    }
    if (Record.DataEncoding != ESensorDataEncoding::None)
    {
        // A data file (the DVS's event files): the call their in-tick export made, with the capture-time identity.
        return FSensorOutput::EmitFrameData(Settings->Identity, Settings->Target, TimingInfo, Record.Channel,
            Record.Extension, Record.Payload, Record.DataEncoding);
    }
    // The call EmitImageChannel / EmitHdrChannel make, with the fields the frame's computing filled from the same
    // inputs (the capture-time raster and camera, the capture-time outputs).
    return FSensorOutput::EmitFrameImage(Settings->Identity, Settings->Target, TimingInfo, Record.Channel, Record.Extension,
        Record.Payload, Record.Raster.X, Record.Raster.Y, Record.Encoding, Record.Camera, Record.Format, Record.Quality);
}

bool UCameraSensorBase::DeliverCapturedFrameForTest(int64 Frame, FCameraFrameOutput&& Output)
{
    if (!TakeFrameSettings(Frame, Output.Settings, /*bKeepSettings*/ false))
    {
        return false;
    }
    DeliverFrame(MoveTemp(Output));
    return true;
}

void UCameraSensorBase::RecordFrameSettings(int64 Frame)
{
    CapturedFrameSettings.Capture(Frame) = MakeFrameSettings();
}

FCameraFrameSettings UCameraSensorBase::MakeFrameSettings()
{
    FCameraFrameSettings Settings;
    Settings.Identity = FSensorOutput::ResolveIdentity(*this);
    Settings.Target = FSensorOutput::ResolveEmitTarget(*this);
    Settings.Raster = FIntPoint(ImageWidth, ImageHeight);
    Settings.bIsHDR = bIsHDR;
    Settings.bExportFrameMetadata = CommonSettings.bExportFrameMetadata;
    Settings.MetadataSubfolder = CommonSettings.MetadataSubfolder;
    return Settings;
}

const FCameraFrameSettings* UCameraSensorBase::GetFrameSettings() const
{
    if (ExportFrameSettings)
    {
        return &*ExportFrameSettings;
    }
    UE_LOG(LogRealisticSensors, Error,
        TEXT("CameraSensorBase %s: a frame emit outside a frame export has no capture-time settings; not emitted"),
        *GetSensorName());
    return nullptr;
}

void UCameraSensorBase::ResetRendezvousSession()
{
    bSessionStatsFinal = false;
#if WITH_EDITOR
    // A recording begins (an init, a session start, a reroute to the next session's folder): its first capture makes
    // the shader rounds (MakeFirstFrameShaderRoundsIfPending; RS ADR-0053).
    bShadersBeforeFirstFramePending = true;
#endif
    WithReadbackSlots([this](TArrayView<const FReadbackQueueSlot> Slots) { Rendezvous.ResetSession(Slots); });
    if (FrameWorker)
    {
        FrameWorker->ResetWaitStats();
    }
    OnSessionStatsReset();
}

TSharedRef<FJsonObject> UCameraSensorBase::SessionStatsToJson(bool bFinal) const
{
    TSharedRef<FJsonObject> Root = Rendezvous.StatsToJson(bFinal);
    if (ComputesFramesOnWorker())
    {
        // The frame worker's account (testbed perf 3d step 7), written always for a sensor that has the stage, 0 when
        // nothing happened: the cap waits (WaitForOldest calls that blocked) and their wall time, and the frames the
        // session's Drop policy dropped whole. NOTE: the waits are timing-dependent: how often the worker is full
        // depends on the machine's load, not on the scene.
        const FSensorFrameWorkerWaitStats Waits = GetFrameWorkerWaitStats();
        Root->SetNumberField(TEXT("frame_worker_waits"), static_cast<double>(Waits.Waits));
        Root->SetNumberField(TEXT("frame_worker_wait_ms"), Waits.WaitSeconds * 1000.0);
        Root->SetNumberField(TEXT("frames_dropped_by_policy"), static_cast<double>(Rendezvous.GetStats().FramesDroppedByPolicy));
    }
    return Root;
}

void UCameraSensorBase::ProcessCapturedData(const FSensorTimingInfo& TimingInfo)
{
    // bSynchronous: PerformCapture flushed every queue, so nothing pending will still arrive.
    WithReadbackSlots([this, &TimingInfo](TArrayView<const FReadbackQueueSlot> Slots)
    {
        Rendezvous.ExportReady(Slots, TimingInfo.bSynchronous,
            [this, &TimingInfo](int64 Frame, TArrayView<const FReadbackRendezvous::ECompanion> PerSlot)
            {
                return ExportDecidedFrame(Frame, PerSlot, TimingInfo);
            });
    });
}

void UCameraSensorBase::OnRecordingSessionStarted()
{
    // The warm-up declaration depends on the session (its mode; per-sensor-lifetime state a
    // sensor's first frames consume): set it, and the session's readback account,
    // before the interface's default restates the config for this session.
    if (!bIsInitialized)
    {
        return;
    }
    // Frames gathered before the session (a capture outside any session) were counted in the account being
    // closed: they go out before it is zeroed, under the identity their capture recorded.
    FlushFrameWorker();
    SessionWarmup = ComputeWarmup();
    ResetRendezvousSession();
    ISensorInterface::OnRecordingSessionStarted();
}

void UCameraSensorBase::OnRecordingSessionEnded()
{
    if (!bIsInitialized)
    {
        return;
    }

    // A free-running session exports each frame ~3 ticks after it is captured, so its last
    // frames are still queued when it stops. Nothing ticks this sensor for this session again:
    // land them now, while the path and counter are still its own.
    FlushManagedReadbacks();
    {
        FScopedExportAccount ExportScope(Rendezvous.GetExportAccount());   // the tail's files are this sensor's too
        DrainCapturedData();
        // The drain GATHERED the tail; with what earlier ticks gathered, it is computed and emitted now, in frame
        // order, the export queue emptied before each frame as the drain does. Here, before the stats are final and
        // the session-end config is written, and while the session still holds the sensor: the capture driver calls
        // this before it flushes the exports, tells the sinks the session ended and drops the session's names
        // (FSensorCaptureDriver::EndSession), and each frame carries the identity its capture recorded. Test:
        // RealisticSensors.CameraSensor.RgbOnWorker.SessionEndDeliversEverything.
        FlushFrameWorker(/*bRoomPerFrame*/ true);
    }
    bSessionStatsFinal = true;

    // The session's readback account: one line, and the config's session_stats.
    if (Rendezvous.LostAnything())
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("ReadbackRendezvous: '%s' LOST DATA this session: %s"),
            *GetSensorName(), *Rendezvous.SummaryLine());
    }
    else
    {
        UE_LOG(LogRealisticSensors, Log, TEXT("ReadbackRendezvous: '%s' session: %s"),
            *GetSensorName(), *Rendezvous.SummaryLine());
    }
    // Frames the session's backlog policy dropped: asked for, so a Warning, not the LOST DATA line (LostAnything does
    // not count them), once per sensor per session.
    if (const int64 DroppedByPolicy = Rendezvous.GetStats().FramesDroppedByPolicy; DroppedByPolicy > 0)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("CameraSensorBase: '%s' dropped %lld whole frame(s) this session under its backlog policy \"drop\" "
                 "(capture kept its rate; session_stats frames_dropped_by_policy)"), *GetSensorName(), DroppedByPolicy);
    }
    if (CommonSettings.bExportConfigMetadata)
    {
        ExportSessionEndConfig();
    }
}

void UCameraSensorBase::DrainCapturedData()
{
    // NOTE: empty the export queue before EVERY drained frame. The tail arrives all at once,
    // and one drained frame of a thermal sensor alone queues ~16 files. With the queue empty
    // before each frame, a frame's own exports always fit. Blocking is acceptable here: the
    // session is over. The DVS and cube drains do the same.
    // (This flush is no longer what keeps the files: the game thread now WAITS for a slot in
    // a full queue instead of skipping the export, and a skip is counted — RS ADR-0041. The
    // flush keeps that wait out of the middle of a frame.)
    FSensorTimingInfo DrainTimingInfo = LastTimingInfo;
    DrainTimingInfo.bSynchronous = true;   // every managed queue was flushed before this
    WithReadbackSlots([this, &DrainTimingInfo](TArrayView<const FReadbackQueueSlot> Slots)
    {
        Rendezvous.DrainAtSessionEnd(Slots,
            [this, &DrainTimingInfo](int64 Frame, TArrayView<const FReadbackRendezvous::ECompanion> PerSlot)
            {
                FSensorExportUtils::FlushPendingExports(5.0f);
                return ExportDecidedFrame(Frame, PerSlot, DrainTimingInfo);
            });
    });
}

// ============================================================================
// ISensorInterface - Naming
// ============================================================================

FString UCameraSensorBase::GetSensorName() const
{
    return FSensorExportUtils::GetComponentExportName(this);
}

// ============================================================================
// ISensorInterface - Export Paths
// ============================================================================

FString UCameraSensorBase::GetExportBasePath() const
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

FString UCameraSensorBase::GetExportPath(const FString& MethodName, int64 FrameNumber, const FString& Extension) const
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

void UCameraSensorBase::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Builder.SetSensor(GetSensorName(), GetSensorType());

    Builder.AddCustomField(TEXT("control_mode"), UEnum::GetValueAsString(CommonSettings.ControlMode));
    Builder.AddCustomField(TEXT("export_sensor_config"), CommonSettings.bExportConfigMetadata);
    Builder.AddCustomField(TEXT("export_frame_metadata"), CommonSettings.bExportFrameMetadata);

    // RS ADR-0036: who owned landscape grass residency for this session — "engine", "deterministic",
    // "uncovered" or "none" (FSensorInterfaceUtils::GetLandscapeGrassRecord: the rule, shared with
    // the cube). Always written. NOTE: fixed at the sensor's init, so a Group sensor initialised
    // before the session took the grass says "engine".
    Builder.AddCustomField(TEXT("landscape_grass"), FSensorInterfaceUtils::GetLandscapeGrassRecord(this));

    // The raster, the projection and the pinhole come from DescribeCamera — the same struct every
    // image record carries (FSensorOutputRecord::CameraIntrinsics), so the file and the record
    // state one camera. Test: RealisticSensors.Sink.ImageRecordsCarryIntrinsics.
    const FSensorCameraIntrinsics Camera = DescribeCamera();

    TSharedPtr<FJsonObject> ResolutionObj = MakeShared<FJsonObject>();
    ResolutionObj->SetNumberField(TEXT("width"), Camera.ImageWidth);
    ResolutionObj->SetNumberField(TEXT("height"), Camera.ImageHeight);
    Builder.AddCustomObject(TEXT("resolution"), ResolutionObj);

    // The projection, and the one model of it that applies. Every
    // camera config carries "projection", "intrinsics" and "ortho"; the model that does not
    // apply is null. An orthographic capture used to export pinhole intrinsics derived from
    // FOVAngle, which an ortho render never reads — identical at OrthoWidth 450 and 400 — so a
    // consumer projecting with them used a different camera than the one that took the image.
    // Test: RealisticSensors.Export.CameraConfigDescribesProjection.
    Builder.AddCustomField(TEXT("projection"), FString(GetCameraProjectionName(Camera.Projection)));
    if (!Camera.IsPinhole())
    {
        // Ref: UE 5.8 SceneCaptureRendering.cpp BuildOrthoMatrix — OrthoWidth spans the image
        // width and the height is OrthoWidth * H / W, so pixels are square. A pixel (u, v) sees
        // the ray parallel to the view axis offset (u - cx) * cm_per_pixel to the camera's right
        // and (v - cy) * cm_per_pixel down (the pixel convention of the perspective cx, cy).
        const double Width = static_cast<double>(OrthoWidth);
        TSharedPtr<FJsonObject> OrthoObj = MakeShared<FJsonObject>();
        OrthoObj->SetNumberField(TEXT("ortho_width"), Width);
        OrthoObj->SetNumberField(TEXT("ortho_height"), Width * ImageHeight / ImageWidth);
        OrthoObj->SetNumberField(TEXT("cm_per_pixel"), Width / ImageWidth);
        OrthoObj->SetNumberField(TEXT("cx"), ImageWidth * 0.5);
        OrthoObj->SetNumberField(TEXT("cy"), ImageHeight * 0.5);
        Builder.AddCustomNull(TEXT("intrinsics"));
        Builder.AddCustomObject(TEXT("ortho"), OrthoObj);
    }
    else
    {
        TSharedPtr<FJsonObject> IntrinsicsObj = MakeShared<FJsonObject>();
        IntrinsicsObj->SetNumberField(TEXT("fx"), Camera.Fx);
        IntrinsicsObj->SetNumberField(TEXT("fy"), Camera.Fy);
        IntrinsicsObj->SetNumberField(TEXT("cx"), Camera.Cx);
        IntrinsicsObj->SetNumberField(TEXT("cy"), Camera.Cy);
        IntrinsicsObj->SetNumberField(TEXT("fov_degrees"), FOVAngle);

        // Row-major K (FCameraIntrinsics::GetCameraMatrix's layout).
        TArray<TSharedPtr<FJsonValue>> CameraMatrixArray;
        for (const double Val : { Camera.Fx, 0.0, Camera.Cx, 0.0, Camera.Fy, Camera.Cy, 0.0, 0.0, 1.0 })
        {
            CameraMatrixArray.Add(MakeShared<FJsonValueNumber>(Val));
        }
        IntrinsicsObj->SetArrayField(TEXT("camera_matrix"), CameraMatrixArray);
        Builder.AddCustomObject(TEXT("intrinsics"), IntrinsicsObj);
        Builder.AddCustomNull(TEXT("ortho"));
    }

    // The show flags this capture was told to change (USceneCaptureComponent::ShowFlagSettings,
    // as authored, in order): a recorded session then says of itself that, e.g., this sensor did
    // not draw the landscape. NOTE: the key is OMITTED when the array is empty, so a sensor that
    // sets none writes the bytes it always wrote (the s12_radiometry golden holds that). The
    // engine ignores an entry whose name is no show flag; it is written here as authored.
    // Test: RealisticSensors.Export.CameraConfigReportsShowFlagSettings.
    const TArray<FEngineShowFlagsSetting>& ShowFlagList = GetShowFlagSettings();
    if (ShowFlagList.Num() > 0)
    {
        TArray<TSharedPtr<FJsonValue>> ShowFlagArray;
        for (const FEngineShowFlagsSetting& Setting : ShowFlagList)
        {
            TSharedPtr<FJsonObject> SettingObj = MakeShared<FJsonObject>();
            SettingObj->SetStringField(TEXT("show_flag"), Setting.ShowFlagName);
            SettingObj->SetBoolField(TEXT("enabled"), Setting.Enabled);
            ShowFlagArray.Add(MakeShared<FJsonValueObject>(SettingObj));
        }
        Builder.GetJsonObject()->SetArrayField(TEXT("show_flag_settings"), ShowFlagArray);
    }

    Builder.AddCustomField(TEXT("capture_source"), static_cast<int64>(CaptureSource));
    Builder.AddCustomField(TEXT("is_hdr"), bIsHDR);
    // ADR-0034 "Coverage": every frame 0..N is written; the leading ones that may be
    // unsettled or lack a channel are declared here. Replaces `async_warmup_frames`, which
    // counted readback latency as if it were absent frames.
    Builder.SetWarmup(SessionWarmup);
    // This session's readback account: `final` false (zeros, not the session's
    // numbers) until the session's end rewrite. Every field, always.
    Builder.AddCustomObject(TEXT("session_stats"), SessionStatsToJson(bSessionStatsFinal));
}

FSensorWarmup UCameraSensorBase::ComputeWarmup() const
{
    // The sensors that inherit "no warm-up":
    //  - RGB (SceneCaptureSensor) and Depth — 0, MEASURED 2026-10-05 for a capture with no
    //    view-state history (bUsingLumen = false; the RGB with manual exposure): on
    //    S12_Radiometry, Manual captures of a static scene, frames 0..5 were the same bytes in
    //    every channel (RGB; depth raw, 16-bit, 8-bit, colorized and rgb) — when frame 0 was the
    //    sensor's first capture ever, and when the session took over a sensor an earlier session
    //    had captured.
    //    With bUsingLumen (the class default) the view state carries history. MEASURED
    //    2026-10-05 on a large outdoor map (Manual captures; hold, move, hold): a class-default
    //    DEPTH sensor equalled a bUsingLumen = false one bit for bit once it had held a pose for
    //    three frames, and differed from it for up to three frames after every move (stale
    //    occlusion: the FIXME in CapturePasses). That is a defect after a move, not a
    //    start-of-session warm-up, so depth stays 0.
    //    TODO(rs-recorder): class-default RGB (Lumen, auto exposure) is measured only this far:
    //    on that map adjacent captures from one pose differed on ~88 % of the pixels (26 % by
    //    more than 8 levels) at EVERY frame, after a move or not — its foliage moves, and the
    //    view state carries temporal AA, Lumen and eye adaptation — so comparing bytes cannot
    //    find where settling ends: it needs a measurement with a tolerance, on a still scene.
    //  - NOTE: DVS — 0 by design. A session's first DVS window is [this, this] and carries no
    //    events; the generator only takes its reference (Ref: ADR-0034 decision A / decision
    //    7). That frame is complete and correct for its window; it is not unsettled data.
    // A sensor with a warm-up overrides (thermal, optical flow).
    return FSensorWarmup();
}

void UCameraSensorBase::PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const
{
    Builder.SetCaptureTime(TimingInfo.FrameNumber, TimingInfo.CaptureStartNs, TimingInfo.CaptureEndNs);
    Builder.SetPose(TimingInfo.CaptureTransform);
}

void UCameraSensorBase::OnExportPathChanged()
{
    if (!bIsInitialized)
    {
        return;
    }

    // Frames already gathered were exported as far as the old in-tick export is concerned: they go out first, under
    // the folder and session their capture recorded (their settings travel with them), not the new path. Test:
    // RealisticSensors.CameraSensor.RgbOnWorker.PathChangeDeliversUnderOldPath.
    FlushFrameWorker();

    // Drop any in-flight async readbacks bound to the old path. They were
    // captured against the previous session's render targets and would
    // otherwise complete and write under the new path with stale frame
    // numbers (the "frame 64 in the new session" symptom). Reset() rebuilds
    // each managed readback in place with its original dimensions; subclass
    // readbacks (ThermalDataAsyncReadback, InstanceAsyncReadback, the
    // per-face cube readbacks) are covered automatically via the registry.
    for (FSensorAsyncReadback* Readback : ManagedReadbacks)
    {
        if (Readback)
        {
            Readback->Reset();
        }
    }
    CapturedFrameSettings.Empty();   // the frames they belonged to were just dropped

    // A reroute opens the next session's folder: its declaration is the next session's, and so
    // is its readback account — the config written there must never restate the previous
    // session's final session_stats. This also drops the
    // emptied frames' companion deadlines.
    SessionWarmup = ComputeWarmup();
    ResetRendezvousSession();

    // Re-emit sensor_config.json at the new path.
    if (CommonSettings.bExportConfigMetadata)
    {
        ExportConfigMetadata();
    }
}

void UCameraSensorBase::SetFrameCounter(int64 NewValue)
{
    if (!bIsInitialized)
    {
        return;
    }

    // Frames already gathered go out first, with the frame numbers their capture stamped (their timing travels with
    // them). Test: RealisticSensors.CameraSensor.RgbOnWorker.FrameCounterDeliversOldNumbers.
    FlushFrameWorker();

    CurrentFrameNumber = NewValue;
    // Drop in-flight readbacks captured at the prior counter so they can't
    // complete and write under the new counter with a stale frame number.
    for (FSensorAsyncReadback* Readback : ManagedReadbacks)
    {
        if (Readback)
        {
            Readback->Reset();
        }
    }
    // ...and their companion deadlines and settings: numbering restarts, so a frame number comes round again.
    Rendezvous.OnQueuesReset();
    CapturedFrameSettings.Empty();
    bFirstCapture = true;
}

void UCameraSensorBase::ExportConfigMetadata()
{
    FSensorMetadataBuilder Builder;
    PopulateConfigMetadata(Builder);
    FSensorOutput::AddProvenance(*this, Builder);
    LastConfigBuilder = Builder;
    bHaveLastConfig = true;
    EmitConfig(Builder);
}

void UCameraSensorBase::ExportSessionEndConfig()
{
    if (!bHaveLastConfig)
    {
        ExportConfigMetadata();
        return;
    }
    // NOTE: the description as last written (the session's opening state) plus the final
    // session_stats — NOT a fresh PopulateConfigMetadata. A fresh one would restate
    // live-world fields at the session's END (the thermal environment: the golden's air
    // temperature moved 3.0 -> 6.4 C across its hour sweep), silently changing what the
    // config says about the session's frames.
    FSensorMetadataBuilder Builder = LastConfigBuilder;
    Builder.AddCustomObject(TEXT("session_stats"), SessionStatsToJson(/*bFinal*/ true));
    EmitConfig(Builder);
}

void UCameraSensorBase::EmitConfig(const FSensorMetadataBuilder& Builder)
{
    // NOTE: synchronous. sensor_config.json is rewritten IN PLACE per lifecycle event (init,
    // reroute, session start), never per frame; the event returns with the file written and
    // the Emit result says whether it landed.
    FSensorOutputRecord Record = FSensorOutput::MakeSidecarRecord(
        *this, TEXT("sensor_config"), TEXT("json"), FSensorPayload::MakeText(Builder.ToJSON(true)));
    Record.bSynchronous = true;
    // File-side reporting follows the FILE sink's own result: with "files" absent from the
    // list there is no file to report on, and another sink's refusal is not a file failure
    // (FSensorOutput counts and logs those).
    const FSensorEmitResult Result = FSensorOutput::Emit(*this, Record);
    if (Result.WasRefusedBy(FName(RS::FileSinkName)))
    {
        UE_LOG(LogRealisticSensors, Error, TEXT("CameraSensorBase: Failed to write %s in %s"),
            *Record.GetRelativeFilePath(), *Record.ExportBasePath);
    }
    else if (Result.WasAcceptedBy(FName(RS::FileSinkName)))
    {
        UE_LOG(LogRealisticSensors, Log, TEXT("CameraSensorBase: Exported sensor config to %s"), *Record.ExportBasePath);
    }
}

void UCameraSensorBase::ExportFrameMetadata(const FSensorTimingInfo& TimingInfo, const TArray<FString>& OutputFiles)
{
    // The switch the frame was captured with (GetFrameSettings).
    const FCameraFrameSettings* FrameSettings = GetFrameSettings();
    if (!FrameSettings || !FrameSettings->bExportFrameMetadata)
    {
        return;
    }
    const FCameraFrameSettings& Settings = *FrameSettings;
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_FrameMetadata);

    FSensorMetadataBuilder Builder;
    PopulateFrameMetadata(TimingInfo, Builder);

    // Entries are relative to the export folder: each is what an emitted record's
    // GetRelativeFilePath said (every image and data file is a record: RS ADR-0040).
    for (const FString& RelativePath : OutputFiles)
    {
        Builder.AddOutputFile(RelativePath);
    }

    // NOTE: the emit (the sinks themselves, FSensorOutput's session counts) is game-thread state: it stays here.
    FSensorOutput::Emit(Settings.Target, FSensorOutput::MakeFrameRecord(
        Settings.Identity, TimingInfo, Settings.MetadataSubfolder, TEXT("json"),
        FSensorPayload::MakeText(Builder.ToJSON(true))));
}

FString UCameraSensorBase::EmitImageChannel(const FSensorTimingInfo& TimingInfo, const FString& Channel,
    const FString& Extension, TArray<FColor>&& Pixels, ESensorPixelEncoding Encoding, EImageExportFormat Format, int32 Quality)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_EmitImage);
    const FCameraFrameSettings* Settings = GetFrameSettings();
    if (!Settings)
    {
        return FString();
    }
    const FIntPoint Raster = GetFrameRaster(TimingInfo);
    // NOTE: the emit (the sinks themselves, FSensorOutput's session counts) is game-thread state: it stays here.
    return FSensorOutput::EmitFrameImage(Settings->Identity, Settings->Target, TimingInfo, Channel, Extension,
        FSensorPayload::MakeLdr(MoveTemp(Pixels)), Raster.X, Raster.Y, Encoding, TimingInfo.CameraIntrinsics, Format, Quality);
}

FString UCameraSensorBase::EmitHdrChannel(const FSensorTimingInfo& TimingInfo, const FString& Channel,
    TArray<FLinearColor>&& Pixels, ESensorPixelEncoding Encoding)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_EmitHdrImage);
    const FCameraFrameSettings* Settings = GetFrameSettings();
    if (!Settings)
    {
        return FString();
    }
    const FIntPoint Raster = GetFrameRaster(TimingInfo);
    // NOTE: the emit (the sinks themselves, FSensorOutput's session counts) is game-thread state: it stays here.
    return FSensorOutput::EmitFrameImage(Settings->Identity, Settings->Target, TimingInfo, Channel, TEXT("exr"),
        FSensorPayload::MakeHdr(MoveTemp(Pixels)), Raster.X, Raster.Y, Encoding, TimingInfo.CameraIntrinsics,
        EImageExportFormat::EXR);
}

FIntPoint UCameraSensorBase::GetFrameRaster(const FSensorTimingInfo& TimingInfo) const
{
    // The raster the frame was CAPTURED at (its pixels are that many), which is the raster of the
    // camera its record carries; for a timing no capture stamped, the exported frame's capture-time
    // raster. Outside a frame export nothing is emitted (GetFrameSettings): no raster.
    if (TimingInfo.CameraIntrinsics.IsSet() || !ExportFrameSettings)
    {
        return GetFrameRaster(TimingInfo, FCameraFrameSettings());
    }
    return GetFrameRaster(TimingInfo, *ExportFrameSettings);
}

FIntPoint UCameraSensorBase::GetFrameRaster(const FSensorTimingInfo& TimingInfo, const FCameraFrameSettings& Settings)
{
    if (TimingInfo.CameraIntrinsics.IsSet())
    {
        return FIntPoint(TimingInfo.CameraIntrinsics->ImageWidth, TimingInfo.CameraIntrinsics->ImageHeight);
    }
    return Settings.Raster;
}

// ============================================================================
// Resolution
// ============================================================================

bool UCameraSensorBase::SetResolution(int32 Width, int32 Height)
{
    if (Width == ImageWidth && Height == ImageHeight)
    {
        return true;
    }
    const FSessionFixedValue Values[] = {
        { FindFProperty<FProperty>(UCameraSensorBase::StaticClass(), GET_MEMBER_NAME_CHECKED(UCameraSensorBase, ImageWidth)), Width },
        { FindFProperty<FProperty>(UCameraSensorBase::StaticClass(), GET_MEMBER_NAME_CHECKED(UCameraSensorBase, ImageHeight)), Height },
    };
    FString Refused;
    return FSensorInterfaceUtils::ChangeSessionFixedField(this, Values,
        [this, Width, Height]
        {
            ImageWidth = Width;
            ImageHeight = Height;
        },
        Refused) == ESessionFixedChange::Applied;
}

float UCameraSensorBase::GetAspectRatio() const
{
    return ImageHeight > 0 ? static_cast<float>(ImageWidth) / static_cast<float>(ImageHeight) : 1.0f;
}

// ============================================================================
// Async Readback
// ============================================================================

bool UCameraSensorBase::IsAsyncReadbackEnabled() const
{
    return AsyncReadback && AsyncReadback->IsInitialized();
}

int32 UCameraSensorBase::GetAsyncLatencyFrames() const
{
    if (AsyncReadback && AsyncReadback->IsInitialized())
    {
        return AsyncReadback->GetTypicalLatencyFrames();
    }
    return 0;
}

bool UCameraSensorBase::PollAsyncRawFrameForFrame(int64 Frame, FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo)
{
    return AsyncReadback && AsyncReadback->IsInitialized() &&
        AsyncReadback->PollRawForFrame(Frame, OutFrame, OutTimingInfo) ==
            FSensorAsyncReadback::EFramePollVerdict::Matched;
}

bool UCameraSensorBase::PollAsyncPixelsHDRForFrame(int64 Frame, TArray<FLinearColor>& OutPixels, FSensorTimingInfo& OutTimingInfo)
{
    return AsyncReadback && AsyncReadback->IsInitialized() &&
        AsyncReadback->PollResultForFrameHDR(Frame, OutPixels, OutTimingInfo) ==
            FSensorAsyncReadback::EFramePollVerdict::Matched;
}

// ============================================================================
// Intrinsics
// ============================================================================

FCameraIntrinsics UCameraSensorBase::GetIntrinsics() const
{
    return FCameraIntrinsics::FromFOV(ImageWidth, ImageHeight, FOVAngle);
}

FSensorCameraIntrinsics UCameraSensorBase::DescribeCamera() const
{
    FSensorCameraIntrinsics Camera;
    Camera.ImageWidth = ImageWidth;
    Camera.ImageHeight = ImageHeight;
    if (ProjectionType == ECameraProjectionMode::Orthographic)
    {
        // No pinhole: an ortho render never reads FOVAngle (PopulateConfigMetadata's note).
        Camera.Projection = ESensorCameraProjection::Orthographic;
        return Camera;
    }
    const FCameraIntrinsics Pinhole = GetIntrinsics();
    Camera.Fx = Pinhole.Fx;
    Camera.Fy = Pinhole.Fy;
    Camera.Cx = Pinhole.Cx;
    Camera.Cy = Pinhole.Cy;
    return Camera;
}

// ============================================================================
// Render Target Format
// ============================================================================

ETextureRenderTargetFormat UCameraSensorBase::GetRenderTargetFormat() const
{
    switch (CaptureSource)
    {
        case SCS_SceneColorHDR:
        case SCS_FinalColorHDR:
        case SCS_SceneColorSceneDepth:
            return ETextureRenderTargetFormat::RTF_RGBA16f;

        case SCS_SceneDepth:
        case SCS_DeviceDepth:
            return ETextureRenderTargetFormat::RTF_R32f;

        default:
            return ETextureRenderTargetFormat::RTF_RGBA8;
    }
}

// ============================================================================
// Post-Process Material
// ============================================================================

bool UCameraSensorBase::AddPostProcessingMaterial(const FString& MaterialPath, float Weight)
{
    UMaterialInterface* Material = Cast<UMaterialInterface>(
        StaticLoadObject(UMaterialInterface::StaticClass(), nullptr, *MaterialPath));

    if (!Material)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("CameraSensorBase: Failed to load PP material: %s"), *MaterialPath);
        return false;
    }

    AddPostProcessingMaterial(Material, Weight);
    return true;
}

void UCameraSensorBase::AddPostProcessingMaterial(UMaterialInterface* Material, float Weight)
{
    if (!Material)
    {
        return;
    }

    UMaterial* BaseMaterial = Material->GetMaterial();
    if (BaseMaterial && BaseMaterial->MaterialDomain != MD_PostProcess)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("CameraSensorBase: Material '%s' is not a Post Process material"),
            *Material->GetName());
    }

    // NOTE: a sensor DECODES this material's output as data, so its shaders must be complete before
    // the first draw. The editor compiles missing shaders on demand, and a draw that finds one missing
    // renders a FALLBACK in its place (EnsureIsComplete's own doc). Measured on the M1 map in a fresh
    // process: the first stencil capture was not a stencil image at all — 90% of pixels not a multiple
    // of 1/255, the lit scene's sky/ground structure decoded as ~114 "class ids" — and every later one
    // was exact; a sensor attached later in the same process was right from its frame 0.
    // So the missing shaders are compiled here, synchronously, at
    // init rather than on a capture. The engine function does nothing outside WITH_EDITOR.
    // Ref: UMaterialInterface::EnsureIsComplete (Engine/Private/Materials/MaterialInterface.cpp).
    Material->EnsureIsComplete();

    FWeightedBlendable Blendable;
    Blendable.Weight = Weight;
    Blendable.Object = Material;
    PostProcessSettings.WeightedBlendables.Array.Add(Blendable);

    // NOTE: a post-process material only runs on a view WITH a view state — the engine's
    // UMaterialInterface::OverrideBlendableSettings returns early on `!View.State` (Materials/
    // Material.cpp) — and a one-shot capture keeps one only with bAlwaysPersistRenderingState.
    // Without it every frame is the lit scene decoded as data: a Lumen-off stencil sensor on M1
    // read 277k of 307k pixels as non-integer class ids on every frame (measured
    // 2026-09-26). ApplyLumenSettings keeps this; see DrawsPostProcessMaterialData.
    if (DrawsPostProcessMaterialData())
    {
        bAlwaysPersistRenderingState = true;
    }

    PostProcessBlendWeight = 1.0f;
    ShowFlags.SetPostProcessing(true);
    ShowFlags.SetPostProcessMaterial(true);

    ShowFlags.SetBloom(false);
    ShowFlags.SetMotionBlur(false);
    ShowFlags.SetToneCurve(false);
    ShowFlags.SetEyeAdaptation(false);
    ShowFlags.SetColorGrading(false);

    UE_LOG(LogRealisticSensors, Log,
        TEXT("CameraSensorBase: Added PP material '%s' weight=%.2f"),
        *Material->GetName(), Weight);
}

void UCameraSensorBase::SetupLockedFinalColorCapture(float ExposureBiasEV)
{
    CaptureSource = ESceneCaptureSource::SCS_FinalColorHDR;

    // Scene-color sources never run post-processing (engine forces the show flag off),
    // so DoF requires a final-color source. Exposure/tonemap stages must then be pinned
    // or they contaminate frame-to-frame differencing.
    ShowFlags.SetEyeAdaptation(false);   // engine-side this also forces AEM_Manual
    ShowFlags.SetToneCurve(false);
    ShowFlags.SetLocalExposure(false);
    ShowFlags.SetColorGrading(false);
    ShowFlags.SetBloom(false);
    ShowFlags.SetVignette(false);
    ShowFlags.SetMotionBlur(false);      // engine-forced off for 2D captures; pinned for cube reuse

    PostProcessSettings.bOverride_AutoExposureMethod = true;
    PostProcessSettings.AutoExposureMethod = EAutoExposureMethod::AEM_Manual;
    PostProcessSettings.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
    PostProcessSettings.AutoExposureApplyPhysicalCameraExposure = false;
    PostProcessSettings.bOverride_AutoExposureBias = true;
    PostProcessSettings.AutoExposureBias = ExposureBiasEV;
    PostProcessBlendWeight = 1.0f;

    UE_LOG(LogRealisticSensors, Log,
        TEXT("CameraSensorBase: Locked final-color capture (SCS_FinalColorHDR, manual EV %+.1f)"),
        ExposureBiasEV);
}

// ============================================================================
// Internal - Render Target Management
// ============================================================================

void UCameraSensorBase::CreateRenderTarget()
{
    ETextureRenderTargetFormat Format = GetRenderTargetFormat();

    bIsHDR = (Format == ETextureRenderTargetFormat::RTF_RGBA16f ||
              Format == ETextureRenderTargetFormat::RTF_RGBA32f ||
              Format == ETextureRenderTargetFormat::RTF_R16f ||
              Format == ETextureRenderTargetFormat::RTF_R32f);

    if (RenderTarget)
    {
        RenderTarget->ReleaseResource();
    }
    else
    {
        RenderTarget = NewObject<UTextureRenderTarget2D>(this, TEXT("SensorRenderTarget"));
    }

    RenderTarget->RenderTargetFormat = Format;
    RenderTarget->TargetGamma = GetRenderTargetGamma();   // set on every creation: the object is reused
    RenderTarget->InitAutoFormat(ImageWidth, ImageHeight);
    RenderTarget->UpdateResourceImmediate(true);

    TextureTarget = RenderTarget;

    OnRenderTargetCreated();

    UE_LOG(LogRealisticSensors, Verbose,
        TEXT("CameraSensorBase: Created RT %dx%d format=%d"),
        ImageWidth, ImageHeight, static_cast<int32>(Format));
}

void UCameraSensorBase::ApplyLumenSettings()
{
    if (bUsingLumen)
    {
        bAlwaysPersistRenderingState = true;

        PostProcessSettings.bOverride_DynamicGlobalIlluminationMethod = true;
        PostProcessSettings.DynamicGlobalIlluminationMethod = EDynamicGlobalIlluminationMethod::Lumen;

        PostProcessSettings.bOverride_ReflectionMethod = true;
        PostProcessSettings.ReflectionMethod = EReflectionMethod::Lumen;

        PostProcessSettings.bOverride_LumenSceneLightingQuality = true;
        PostProcessSettings.LumenSceneLightingQuality = 1.0f;
    }
    else
    {
        // Unlit/thermal pass: persist the ViewState only if GDF sun-shadows are opted in
        // (ADR-0014, its folded GDF section), or the image is a post-process material's output (the engine
        // skips PP materials on a view without one — AddPostProcessingMaterial's NOTE).
        // Otherwise a one-shot capture tears down its ViewState each frame (the golden RGB camera
        // relies on that: no temporal history) and the material-driven GDF reads a dead uniform 0.
        bAlwaysPersistRenderingState = bThermalUsesDistanceFieldShadows || DrawsPostProcessMaterialData();

        PostProcessSettings.bOverride_DynamicGlobalIlluminationMethod = false;
        PostProcessSettings.bOverride_ReflectionMethod = false;
        PostProcessSettings.bOverride_LumenSceneLightingQuality = false;

        // NOTE: Log, not Warning: whether the picture suffers depends on the MAP (a post-process
        // volume that fixes the exposure makes this harmless), and every byte-exact test camera
        // sets the switch off on purpose. MEASURED 2026-11-16 on a sunlit outdoor map: mean
        // brightness 1 of 255 with no view state, 89 with one, 28-111 with a fixed exposure (all before
        // RS ADR-0056: the pictures were not screen-encoded yet).
        if (bAlwaysPersistRenderingState)
        {
            UE_LOG(LogRealisticSensors, Log,
                TEXT("%s: bUsingLumen is off: the project's lighting method is kept; a view state is kept for this sensor's own pass"),
                *GetName());
        }
        else
        {
            UE_LOG(LogRealisticSensors, Log,
                TEXT("%s: bUsingLumen is off: the project's lighting method is kept and no view state is kept between "
                     "frames. The engine's auto exposure then cannot adapt, so on a map without a fixed exposure a "
                     "finished-colour picture can be black: fix the exposure in the sensor's PostProcessSettings or "
                     "turn bUsingLumen on"),
                *GetName());
        }
    }
}

void UCameraSensorBase::VerifyDistanceFieldSupport() const
{
    // ADR-0014 (the folded GDF section) "THE LANDMINE": if a level enables HWRT and sets
    // r.DistanceFields.SupportEvenIfHardwareRayTracingSupported=0, mesh DFs are NOT
    // generated and the GDF cone-trace silently reports "fully lit" everywhere. Fail
    // loud at init rather than render wrong shadows. Defaults (1/1) are safe.
    const auto ReadCVarInt = [](const TCHAR* Name, int32 Default) -> int32
    {
        if (const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name))
        {
            return CVar->GetInt();
        }
        return Default;
    };

    const int32 GenMeshDF   = ReadCVarInt(TEXT("r.GenerateMeshDistanceFields"), 0);
    const int32 SupportHWRT  = ReadCVarInt(TEXT("r.DistanceFields.SupportEvenIfHardwareRayTracingSupported"), 1);

    if (GenMeshDF != 1)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("%s: bThermalUsesDistanceFieldShadows is ON but r.GenerateMeshDistanceFields=%d "
                 "(need 1). Mesh distance fields are not generated — the GDF sun-shadow trace "
                 "will read fully-lit everywhere. Enable DFs in project/plugin config (ADR-0013)."),
            *GetSensorName(), GenMeshDF);
    }

    if (SupportHWRT != 1)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("%s: bThermalUsesDistanceFieldShadows is ON but "
                 "r.DistanceFields.SupportEvenIfHardwareRayTracingSupported=%d (need 1). Under HWRT "
                 "this disables mesh DF generation — GDF sun-shadow will silently report fully lit "
                 "(ADR-0013 landmine). Set it to 1."),
            *GetSensorName(), SupportHWRT);
    }
}

// ============================================================================
// Internal - Async Readback
// ============================================================================

void UCameraSensorBase::InitializeAsyncReadback()
{
    if (AsyncReadback)
    {
        return;
    }

    AsyncReadback = MakeUnique<FSensorAsyncReadback>();

    if (!AsyncReadback->Initialize(ImageWidth, ImageHeight, bIsHDR ? ESensorReadbackFormat::Hdr16f : ESensorReadbackFormat::Ldr8))
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("CameraSensorBase: Failed to initialize async readback"));
        AsyncReadback.Reset();
        return;
    }
    RegisterManagedReadback(AsyncReadback.Get());
}

void UCameraSensorBase::ShutdownAsyncReadback()
{
    if (AsyncReadback)
    {
        UnregisterManagedReadback(AsyncReadback.Get());
        AsyncReadback->Shutdown();
        AsyncReadback.Reset();
    }
}

void UCameraSensorBase::RegisterManagedReadback(FSensorAsyncReadback* Readback)
{
    if (Readback)
    {
        ManagedReadbacks.AddUnique(Readback);
    }
}

void UCameraSensorBase::UnregisterManagedReadback(FSensorAsyncReadback* Readback)
{
    ManagedReadbacks.Remove(Readback);
}

void UCameraSensorBase::EnqueueAsyncReadback(const FSensorTimingInfo& TimingInfo)
{
    if (AsyncReadback && AsyncReadback->IsInitialized() && RenderTarget)
    {
        EnqueueSlotReadback(*AsyncReadback, RenderTarget, TimingInfo);
    }
}

void UCameraSensorBase::EnqueueSlotReadback(FSensorAsyncReadback& Queue, UTextureRenderTarget2D* Target,
                                            const FSensorTimingInfo& TimingInfo)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_EnqueueReadback);
    if (Queue.EnqueueReadback(Target, TimingInfo))
    {
        return;
    }
    TArray<FCameraReadbackSlot> Slots;
    GatherReadbackSlots(Slots);
    if (const FCameraReadbackSlot* Slot = Slots.FindByPredicate([&Queue](const FCameraReadbackSlot& S) { return S.Queue == &Queue; }))
    {
        Rendezvous.NoteEnqueueRefused(TimingInfo.FrameNumber, Slot->Name, Slot->bRequired);
    }
    // NOTE: a queue that is not one of the slots is not in the rendezvous's frame set: nothing of
    // its frame is counted there, so there is nothing to account for.
}

// ============================================================================
// Internal - Visualization RT
// ============================================================================

void UCameraSensorBase::CreateVisualizationRT()
{
    ReleaseVisualizationRT();

    VisualizationRT = NewObject<UTextureRenderTarget2D>(this, TEXT("VisualizationRT"));
    VisualizationRT->RenderTargetFormat = ETextureRenderTargetFormat::RTF_RGBA8;
    VisualizationRT->TargetGamma = GetVisualizationGamma();
    VisualizationRT->InitAutoFormat(ImageWidth, ImageHeight);
    VisualizationRT->UpdateResourceImmediate(true);

    UE_LOG(LogRealisticSensors, Verbose,
        TEXT("CameraSensorBase: Created VisualizationRT %dx%d"), ImageWidth, ImageHeight);
}

void UCameraSensorBase::ReleaseVisualizationRT()
{
    if (VisualizationRT)
    {
        VisualizationRT->ReleaseResource();
        VisualizationRT = nullptr;
    }
}

void UCameraSensorBase::UploadVisualizationPayload(const FSensorPayloadRef& Pixels)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_UploadVisualization);
    // NOTE: the live view, read on the game thread, as UploadVisualizationPixels. The render command holds the
    // payload (shared, never changed; the file sink may be encoding the same pixels on the export pool) instead of a
    // copy of the pixels.
    if (!VisualizationRT || Pixels->GetKind() != ESensorRecordKind::LdrImage || Pixels->Num() != ImageWidth * ImageHeight)
    {
        return;
    }
    FTextureRenderTargetResource* Resource = VisualizationRT->GameThread_GetRenderTargetResource();
    if (!Resource)
    {
        return;
    }
    const int32 Width = ImageWidth;
    const int32 Height = ImageHeight;
    ENQUEUE_RENDER_COMMAND(UploadVisualizationPayload)(
        [Resource, Pixels, Width, Height](FRHICommandListImmediate& RHICmdList)
        {
            FTextureRHIRef Tex = Resource->GetRenderTargetTexture();
            if (!Tex.IsValid())
            {
                return;
            }
            FUpdateTextureRegion2D Region(0, 0, 0, 0, Width, Height);
            RHICmdList.UpdateTexture2D(Tex, 0, Region, Width * sizeof(FColor),
                reinterpret_cast<const uint8*>(Pixels->GetLdr().GetData()));
        });
}

void UCameraSensorBase::UploadVisualizationPixels(const TArray<FColor>& Pixels)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_UploadVisualization);
    // NOTE: the LIVE view, read on the game thread: the visualization target and its raster (it was made at
    // ImageWidth x ImageHeight at init), and a render command enqueued from here. It stays on the game thread
    // when the per-pixel work moves to a worker; a frame of another raster is not uploaded.
    if (!VisualizationRT || Pixels.Num() != ImageWidth * ImageHeight)
    {
        return;
    }

    FTextureRenderTargetResource* Resource = VisualizationRT->GameThread_GetRenderTargetResource();
    if (!Resource)
    {
        return;
    }

    int32 Width = ImageWidth;
    int32 Height = ImageHeight;

    ENQUEUE_RENDER_COMMAND(UploadVisualizationPixels)(
        [Resource, PixelsCopy = Pixels, Width, Height](FRHICommandListImmediate& RHICmdList)
        {
            FTextureRHIRef Tex = Resource->GetRenderTargetTexture();
            if (!Tex.IsValid())
            {
                return;
            }

            FUpdateTextureRegion2D Region(0, 0, 0, 0, Width, Height);

            RHICmdList.UpdateTexture2D(
                Tex,
                0,
                Region,
                Width * sizeof(FColor),
                reinterpret_cast<const uint8*>(PixelsCopy.GetData())
            );
        });
}

// ============================================================================
// Internal - Timing
// ============================================================================

void UCameraSensorBase::UpdateStats(float ProcessingTimeMs)
{
    CaptureStats.TotalFramesCaptured++;
    CaptureStats.TotalCaptureTime += static_cast<float>(LastTimingInfo.GetIntervalSeconds());
    CaptureStats.UpdateProcessingTime(ProcessingTimeMs);

    if (CaptureStats.TotalCaptureTime > 0.0f)
    {
        CaptureStats.AverageFPS = static_cast<float>(CaptureStats.TotalFramesCaptured) / CaptureStats.TotalCaptureTime;
    }
}

// ============================================================================
// Internal - Parent Hierarchy
// ============================================================================

void UCameraSensorBase::RefreshParentCache() const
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

    if (Parent == Owner->GetRootComponent())
    {
        bParentCacheDirty = false;
        return;
    }

    CachedParentGroupComponent = Parent;
    bParentCacheDirty = false;
}

USceneComponent* UCameraSensorBase::GetParentGroupComponent() const
{
    if (bParentCacheDirty)
    {
        RefreshParentCache();
    }
    return CachedParentGroupComponent.Get();
}
