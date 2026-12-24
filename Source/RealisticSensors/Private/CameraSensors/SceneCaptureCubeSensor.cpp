#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "Core/SensorOutput.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorMetadata.h"
#include "Core/LogCategories.h"
#include "Core/MainViewportSwitch.h"
#include "Core/PackedWorld.h"
#include "Core/ScreenGamma.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Dom/JsonObject.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderingThread.h"   // FlushRenderingCommands - synchronous capture

// ============================================================================
// Static Data
// ============================================================================

const TCHAR* USceneCaptureCubeSensor::FaceNames[NumFaces] = {
    TEXT("PosX"), TEXT("NegX"),
    TEXT("PosY"), TEXT("NegY"),
    TEXT("PosZ"), TEXT("NegZ")
};

FString USceneCaptureCubeSensor::FaceSlotName(int32 Face)
{
    return FString::Printf(TEXT("face_%s"), FaceNames[Face]);
}

// RS ADR-0046: each face looks along its named axis in the sensor's frame (UE: X forward, Y right,
// Z up). A face's capture component looks along its own +X, FRotator(Pitch, Yaw, Roll).Vector() =
// (cos Pitch * cos Yaw, cos Pitch * sin Yaw, sin Pitch). Roll is 0 on every row: the image's top
// points along +Z for the four horizontal faces, -X for PosZ and +X for NegZ.
// NOTE: RS 264a0685 (2026-02-16) negated every row, which put PosZ / NegZ right and turned the four
// horizontal faces round (PosX looked along -X) until this table was fixed. A capture's
// sensor_config.json `faces[].rotation_offset` is written from this table, so it states the
// rotation each face used, old captures included.
// Test: RealisticSensors.CubeSensor.Faces.LookAlongTheirNames (the table) and .RenderTheirNamedAxis
// (a real render, real RHI only).
const FRotator USceneCaptureCubeSensor::FaceRotations[NumFaces] = {
    FRotator(  0.0f,    0.0f, 0.0f),   // PosX: looks along +X (forward)
    FRotator(  0.0f,  180.0f, 0.0f),   // NegX: looks along -X (back)
    FRotator(  0.0f,   90.0f, 0.0f),   // PosY: looks along +Y (right)
    FRotator(  0.0f,  -90.0f, 0.0f),   // NegY: looks along -Y (left)
    FRotator( 90.0f,    0.0f, 0.0f),   // PosZ: looks along +Z (up)
    FRotator(-90.0f,    0.0f, 0.0f)    // NegZ: looks along -Z (down)
};

// ============================================================================
// Construction
// ============================================================================

USceneCaptureCubeSensor::USceneCaptureCubeSensor()
{
    SetRecommendedDefaults();
}

void USceneCaptureCubeSensor::SetRecommendedDefaults()
{
    Outputs.bEnabled = true;
    Outputs.Subfolder = TEXT("rgb");
    Outputs.Format = EImageExportFormat::PNG;
    Outputs.Quality = 90;
}

TOptional<FInt32Interval> USceneCaptureCubeSensor::GetSessionFixedRange(const FProperty* Property) const
{
    // The UPROPERTY clamps: a 0-size face target is a fatal engine check at init.
    if (Property && Property->GetOwnerStruct() == USceneCaptureCubeSensor::StaticClass()
        && Property->GetFName() == GET_MEMBER_NAME_CHECKED(USceneCaptureCubeSensor, FaceResolution))
    {
        return FInt32Interval(64, 2048);
    }
    return {};
}

#if WITH_EDITOR
void USceneCaptureCubeSensor::PreEditChange(FProperty* PropertyAboutToChange)
{
    Super::PreEditChange(PropertyAboutToChange);
    SessionFixedEdit.Begin(this, PropertyAboutToChange);
}

void USceneCaptureCubeSensor::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
    Super::PostEditChangeProperty(PropertyChangedEvent);

    // The editor has written the field already: the one path does the rest, and a refused value is
    // put back (CanEditChange keeps it read-only while a running session records the sensor).
    SessionFixedEdit.End(this, PropertyChangedEvent.MemberProperty);
}

bool USceneCaptureCubeSensor::CanEditChange(const FProperty* InProperty) const
{
    if (!Super::CanEditChange(InProperty))
    {
        return false;
    }
    FString RecordedBy;
    return !(GetSessionFixedRange(InProperty).IsSet()
        && FSensorInterfaceUtils::IsInRunningSession(const_cast<USceneCaptureCubeSensor*>(this), RecordedBy));
}
#endif

// ============================================================================
// Sensor Lifecycle
// ============================================================================

void USceneCaptureCubeSensor::InitializeSensor()
{
    Super::InitializeSensor();

    FramesExported = 0;
    bFirstCapture = true;

    CreateFaceCaptures();
    ResetSessionStats();

    UE_LOG(LogRealisticSensors, Log,
        TEXT("SceneCaptureCubeSensor: Initialized '%s' (%dx%d per face, 6 faces)"),
        *GetSensorName(), FaceResolution, FaceResolution);

    // An image sensor outside the camera base: the same one Warning in a packed world (Core/PackedWorld.h).
    RS::PackedWorld::WarnIfPacked(GetWorld(), RS::PackedWorld::ESensorKind::Picture, GetSensorName());
}

void USceneCaptureCubeSensor::TeardownSensor()
{
    // The frames in the frame worker go out first, under the identity their capture recorded, before the export queue
    // is flushed (USensorBase::TeardownSensor), as a camera sensor's (UCameraSensorBase::TeardownSensor). A frame still
    // in a readback queue was captured outside any session: it is dropped with the queues.
    Pipeline.FlushFrameWorker();
    // The ended session's final account is not the next init's: USensorBase::InitializeSensor
    // writes sensor_config.json before this class's init runs
    // (a re-init restated the old session's `final: true` stats).
    ResetSessionStats();
    DestroyFaceCaptures();
    Pipeline.OnQueuesReset();
    CapturedOutputs.Empty();
    Super::TeardownSensor();
}

void USceneCaptureCubeSensor::OnExportPathChanged()
{
    // A reroute opens another folder (UCameraSensorBase's rule): a face readback captured for the
    // old path must not land in the new one, and the config written there must not restate the
    // old session's final session_stats.
    if (bIsInitialized)
    {
        Pipeline.FlushFrameWorker();   // already gathered: out first, under the folder their capture recorded
        ResetFaceReadbacks();
        bFirstCapture = true;
    }
    ResetSessionStats();
    Super::OnExportPathChanged();   // rewrites sensor_config.json at the new path
}

void USceneCaptureCubeSensor::ResetFaceReadbacks()
{
    for (int32 Face = 0; Face < NumFaces; ++Face)
    {
        if (FaceReadbacks[Face])
        {
            FaceReadbacks[Face]->Reset();
        }
    }
    Pipeline.OnQueuesReset();   // the emptied frames' deadlines and settings: a frame number may come round again
    CapturedOutputs.Empty();
}

void USceneCaptureCubeSensor::ResetSessionStats()
{
    Super::ResetSessionStats();
    Pipeline.ResetSession();
}

TSharedRef<FJsonObject> USceneCaptureCubeSensor::SessionStatsToJson() const
{
    return Pipeline.SessionStatsToJson(bSessionStatsFinal);
}

void USceneCaptureCubeSensor::SetFrameCounter(int64 NewValue)
{
    // Mirror UCameraSensorBase::SetFrameCounter for this USensorBase-derived
    // sensor, which has no ManagedReadbacks registry: reset the counter AND drop
    // every in-flight face readback. StartRecording calls this at session start,
    // so without it a Manual session opened after a free-running one finds all six
    // face queues holding a consistent stale frame; the ADR-0025 rendezvous agrees
    // on it and exports it as this session's frame 0. Reasoned from the rendezvous
    // + the ManagedReadbacks fix; NOTE: verified by parallel, a
    // cube-in-Manual run is still owed to measure it.
    // The frames in the frame worker have their own numbers: they go out first.
    Pipeline.FlushFrameWorker();
    CurrentFrameNumber = NewValue;
    ResetFaceReadbacks();
    bFirstCapture = true;
}

// ============================================================================
// Face Capture Setup
// ============================================================================

void USceneCaptureCubeSensor::CreateFaceCaptures()
{
    CaptureComponents.SetNum(NumFaces);
    FaceRenderTargets.SetNum(NumFaces);

    for (int32 Face = 0; Face < NumFaces; ++Face)
    {
        // Create render target
        UTextureRenderTarget2D* RT = NewObject<UTextureRenderTarget2D>(this);
        RT->RenderTargetFormat = RTF_RGBA8;
        // Screen-encoded once, by the tonemapper: a linear target with the screen's gamma (RS ADR-0056).
        RT->TargetGamma = RS::ScreenGamma;
        RT->InitCustomFormat(FaceResolution, FaceResolution, PF_B8G8R8A8, /*bInForceLinearGamma*/ true);
        RT->UpdateResourceImmediate(true);
        FaceRenderTargets[Face] = RT;

        // Create capture component
        USceneCaptureComponent2D* Capture = NewObject<USceneCaptureComponent2D>(GetOwner());
        Capture->SetupAttachment(this);
        Capture->SetRelativeRotation(FaceRotations[Face]);
        Capture->RegisterComponent();

        Capture->TextureTarget = RT;
        Capture->FOVAngle = 90.0f;
        Capture->CaptureSource = ESceneCaptureSource::SCS_FinalColorLDR;
        Capture->bCaptureEveryFrame = false;
        Capture->bCaptureOnMovement = false;

        // Match CameraSensorBase Lumen settings for quality
        Capture->bAlwaysPersistRenderingState = bUsingLumen;
        if (bUsingLumen)
        {
            Capture->PostProcessSettings.bOverride_DynamicGlobalIlluminationMethod = true;
            Capture->PostProcessSettings.DynamicGlobalIlluminationMethod = EDynamicGlobalIlluminationMethod::Lumen;
            Capture->PostProcessSettings.bOverride_ReflectionMethod = true;
            Capture->PostProcessSettings.ReflectionMethod = EReflectionMethod::Lumen;
            Capture->PostProcessSettings.bOverride_LumenSceneLightingQuality = true;
            Capture->PostProcessSettings.LumenSceneLightingQuality = 1.0f;
        }

        Capture->ShowFlags.SetVignette(false);
        Capture->ShowFlags.SetBloom(false);
        Capture->ShowFlags.SetLensFlares(false);
        Capture->ShowFlags.SetEyeAdaptation(false);
        Capture->ShowFlags.SetMotionBlur(false);
        Capture->ShowFlags.SetToneCurve(false);

        CaptureComponents[Face] = Capture;

        // Create async readback
        FaceReadbacks[Face] = MakeUnique<FSensorAsyncReadback>();
        FaceReadbacks[Face]->Initialize(FaceResolution, FaceResolution, ESensorReadbackFormat::Ldr8);
        // NOTE: cube sensor inherits from USensorBase, not UCameraSensorBase,
        // so it can't use the latter's ManagedReadbacks registry: SetFrameCounter
        // and OnExportPathChanged reset the six faces themselves (ResetFaceReadbacks).
    }
}

void USceneCaptureCubeSensor::DestroyFaceCaptures()
{
    for (int32 Face = 0; Face < NumFaces; ++Face)
    {
        if (FaceReadbacks[Face])
        {
            FaceReadbacks[Face]->Shutdown();
            FaceReadbacks[Face].Reset();
        }

        if (CaptureComponents.IsValidIndex(Face) && CaptureComponents[Face])
        {
            CaptureComponents[Face]->DestroyComponent();
        }
    }

    CaptureComponents.Empty();
    FaceRenderTargets.Empty();
}

// ============================================================================
// ProcessCapture
// ============================================================================

bool USceneCaptureCubeSensor::ProcessCapture(const FSensorTimingInfo& TimingInfo)
{
    // With the world's main view skipped the faces' images change (MainViewportSwitch.h NOTE): say so, once.
    FRsMainViewportSwitch::NoteCubeCapture(GetWorld());

    if (TimingInfo.bSynchronous || bFirstCapture)
    {
        // NOTE: the first capture of a session drains the render thread in EVERY mode (the
        // UCameraSensorBase rule), and a synchronous one drains it every
        // time. A frame-0 capture otherwise renders against render targets whose RHI
        // resource may not exist yet — the "TextureRHI is invalid for frame 0" enqueue miss
        // was measured on exactly these faces, and it desynchronises the
        // six queues for the rest of the session.
        bFirstCapture = false;
        FlushRenderingCommands();
    }

    // One capture, as every sensor with readback queues runs it (SensorFramePipeline.h). Every face file it submits is
    // this sensor's in the session's account (session_stats `files_skipped`, the camera base's rule; RS ADR-0041).
    // NOTE: what differs from a camera sensor: the render-thread flush above, which a synchronous capture makes every
    // time here and a camera sensor only at a session's first capture; no shader rounds before a first frame
    // (UCameraSensorBase::MakeFirstFrameShaderRoundsIfPending); and the return value, false when this capture gathered
    // no frame, for which USensorBase::PerformCapture broadcasts no OnCaptureComplete.
    FScopedExportAccount ExportScope(Pipeline.GetRendezvous().GetExportAccount());
    Pipeline.CollectFinishedFrames();
    Pipeline.MakeRoomForCapture(TimingInfo);
    Pipeline.RecordFrame(TimingInfo.FrameNumber);

    CaptureFaces(TimingInfo);

    if (TimingInfo.bSynchronous)
    {
        // Nothing ticks this sensor again before the caller expects this frame (world Manual
        // mode: files on disk; a synchronous controller: the export in this tick):
        // block until all six faces are retrievable, so the export below runs
        // flushed against a full set instead of an empty one.
        for (int32 Face = 0; Face < NumFaces; ++Face)
        {
            if (FaceReadbacks[Face])
            {
                FaceReadbacks[Face]->FlushPending();
            }
        }
    }

    // Gather the frames all six faces have landed, under the catch-up budget (flushed when synchronous).
    const int32 Exported = Pipeline.ExportReady(TimingInfo);
    if (TimingInfo.bSynchronous)
    {
        Pipeline.FlushFrameWorker();   // ...and deliver this one before the capture returns
    }
    return Exported > 0;
}

void USceneCaptureCubeSensor::CaptureFaces(const FSensorTimingInfo& TimingInfo)
{
    // Capture all 6 faces
    // FIXME: with bUsingLumen (the class default) each face component keeps a view state
    // (bAlwaysPersistRenderingState), so each face is culled by the occlusion results of the
    // PREVIOUS capture and, by reading, misses surfaces for a few frames after the host moves —
    // the defect measured on a depth sensor (UCameraSensorBase::CapturePasses: 121 to 5803 pixels
    // in the first frame after a move). Not measured on the cube. These renders do not go through
    // UCameraSensorBase::RenderCapturePass (the cube is not a camera sensor); the proper version
    // has to decide the same as for RGB — the faces are lit images made of the history a camera
    // cut restarts — and with bUsingLumen = false there is no view state and nothing to fix.
    // FIXME: a face's image depends on its place in this loop, not only on its rotation. MEASURED
    // (ADR-0046's fix, testbed six_sensors golden, cube with bUsingLumen = false): the face at yaw 90
    // was index 3 (NegY, captured after yaw 180, 0 and -90) and is now index 2 (PosY, after yaw 0
    // and 180). At the same relative rotation, its frames 2-4 (17 h, the sun moved at frame 2) differ
    // from before in 591 / 603 / 1706 of 5184 pixels: darker overall (mean luma -4.8 / -5.1 / -32.4;
    // darker / brighter 280 / 311, 291 / 312, 1190 / 516), and every luma change over 20 levels is
    // darker. The changed pixels lie in rows 28-69 of 72 in frames 2-3 (the lower part of the face)
    // and all over frame 4 (the host tilted). Frames 0, 1, 5 and 6 are identical, and so are the
    // other five faces. Deterministic: two runs of the fixed build were byte-identical, and ~45 runs
    // before the fix all reproduced the old image. Cause UNKNOWN. A suspect was the virtual shadow
    // map cache the six face renders share (with Lumen off a face keeps no view state, and a view
    // without one gets VSM cache key 0: engine VirtualShadowMapClipmap.cpp:330-333). Half of that test
    // was run (testbed, 2026-11-02, session Golden_SixSensors_vsmoff_1793592365): on the fixed build,
    // r.Shadow.Virtual.Cache=0 changes the index-2 face's frames 2-4 by at most 20 pixels and leaves
    // them just as dark (591 / 604 / 1707 pixels from the old image), so the cache does not shape the
    // face at index 2. Not run: the build before the fix with the cache off (did the cache make the old
    // index-3 image brighter?), and the direct test: in one frame, capture the same face first and
    // last, and compare.
    for (int32 Face = 0; Face < NumFaces; ++Face)
    {
        if (CaptureComponents[Face])
        {
            CaptureComponents[Face]->CaptureScene();
        }
    }

    // Enqueue async readback for all 6
    FSensorTimingInfo CaptureTimingInfo = TimingInfo;
    CaptureTimingInfo.CaptureTransform = GetComponentTransform();

    for (int32 Face = 0; Face < NumFaces; ++Face)
    {
        if (FaceReadbacks[Face] && FaceRenderTargets[Face]
            && !FaceReadbacks[Face]->EnqueueReadback(FaceRenderTargets[Face], CaptureTimingInfo)
            && FaceReadbacks[Face]->IsInitialized())
        {
            // Refused (no render-target resource): the frame is a named drop, not unaccounted. Only
            // an initialized face is one of the pipeline's slots (GatherReadbackSlots).
            Pipeline.NoteEnqueueRefused(*FaceReadbacks[Face], CaptureTimingInfo.FrameNumber);
        }
    }
}

void USceneCaptureCubeSensor::OnRecordingSessionStarted()
{
    // A frame gathered before the session belongs to none, or to an earlier one: out now, before the account restarts.
    Pipeline.FlushFrameWorker();
    // NOTE: USensorBase's resets the session's stats (through ResetSessionStats above) and THEN restates the config,
    // so the restated sensor_config.json carries this session's stats, not the previous session's final account.
    // Test: RealisticSensors.CameraSensor.SessionStats.CubeSameFolderSessionStartIsNotFinal.
    Super::OnRecordingSessionStarted();
}

void USceneCaptureCubeSensor::OnRecordingSessionEnded()
{
    if (!bIsInitialized)
    {
        return;
    }

    // Nothing ticks this sensor for the session again: flush the six faces, gather every frame they hold, and deliver
    // everything the frame worker has (the camera base's order).
    for (int32 Face = 0; Face < NumFaces; ++Face)
    {
        if (FaceReadbacks[Face])
        {
            FaceReadbacks[Face]->FlushPending();
        }
    }
    {
        FScopedExportAccount ExportScope(Pipeline.GetRendezvous().GetExportAccount());
        Pipeline.DrainReadbacks(LastTimingInfo);
        Pipeline.FlushFrameWorker(/*bRoomPerFrame*/ true);
    }
    Pipeline.LogSessionEnd();
    Super::OnRecordingSessionEnded();   // the final session_stats: after the drain, which they count
}

// ============================================================================
// ISensorFrameSource: one frame = six faces, or nothing
// ============================================================================

void USceneCaptureCubeSensor::GatherReadbackSlots(TArray<FReadbackQueueSlot>& Out) const
{
    for (int32 Face = 0; Face < NumFaces; ++Face)
    {
        if (FaceReadbacks[Face] && FaceReadbacks[Face]->IsInitialized())
        {
            Out.Add(FReadbackQueueSlot{FaceReadbacks[Face].Get(), FaceSlotName(Face), true});
        }
    }
}

FSensorFrameSettings USceneCaptureCubeSensor::MakeFrameSettings()
{
    FSensorFrameSettings Settings = FSensorFrameSettings::FromSensor(*this);
    Settings.Raster = FIntPoint(FaceResolution, FaceResolution);
    return Settings;
}

void USceneCaptureCubeSensor::RecordFrameSettings(int64 Frame)
{
    CapturedOutputs.Capture(Frame) = Outputs;
}

void USceneCaptureCubeSensor::ReleaseFrameSettings(int64 Frame)
{
    FImageOutputConfig Released;
    CapturedOutputs.Take(Frame, Released);
}

FSensorAsyncReadback::EFramePollVerdict USceneCaptureCubeSensor::PollFaceForFrame(int32 Face, int64 Frame,
    FSensorReadbackFrame& OutFrame, FSensorTimingInfo& OutTimingInfo)
{
    return FaceReadbacks[Face]
        ? FaceReadbacks[Face]->PollRawForFrame(Frame, OutFrame, OutTimingInfo)
        : FSensorAsyncReadback::EFramePollVerdict::Missed;
}

bool USceneCaptureCubeSensor::GatherFrame(const FReadbackFrame& Frame, FSensorFrameCompute& OutCompute)
{
    // With the Outputs now, the frame could take another frame's channel and format: refused, as a camera sensor's.
    FCubeFrameInput In;
    if (!CapturedOutputs.Take(Frame.Frame, In.Outputs))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SceneCaptureCubeSensor %s: frame %lld has no capture-time Outputs; not exported"),
            *GetSensorName(), Frame.Frame);
        return false;
    }

    // The rendezvous decided Frame: all six faces have it landed (ADR-0025's pairing, now in
    // FReadbackRendezvous — the cube wrote 1 file per session when each face was polled on
    // its own). Poll each for exactly Frame, raw: the worker converts them (ComputeFrame).
    for (int32 Face = 0; Face < NumFaces; ++Face)
    {
        FSensorTimingInfo FaceTimingInfo;
        FSensorReadbackFrame& Landed = In.Faces[Face];
        auto Verdict = PollFaceForFrame(Face, Frame.Frame, Landed, FaceTimingInfo);
        // The queue itself refuses a short payload (FSensorAsyncReadback::PollRawForFrame), so only an override of
        // PollFaceForFrame can bring one here. It is stopped here, not at its conversion on the worker: there the frame
        // is already counted as exported, and the other five faces would go out without it.
        const int32 ExpectedBytes = Landed.Width * Landed.Height * static_cast<int32>(sizeof(FColor));
        if (Verdict == FSensorAsyncReadback::EFramePollVerdict::Matched && Landed.Bytes.Num() != ExpectedBytes)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("SceneCaptureCubeSensor: face %d of frame %lld landed %d bytes, expected %d"),
                Face, Frame.Frame, Landed.Bytes.Num(), ExpectedBytes);
            Verdict = FSensorAsyncReadback::EFramePollVerdict::Missed;
        }
        // Braces to the layer's belt: a decided frame that does not poll means the rendezvous
        // is wrong, and that must be loud rather than half a cube: the whole frame is lost, and counted so.
        // Test: RealisticSensors.CubeSensor.OnWorker.OneFaceMissingLosesTheFrame.
        if (Verdict != FSensorAsyncReadback::EFramePollVerdict::Matched)
        {
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("SceneCaptureCubeSensor: face %d did not poll decided frame %lld (verdict=%d) - ")
                TEXT("frame not exported; this indicates a rendezvous bug"),
                Face, Frame.Frame, static_cast<int32>(Verdict));
            return false;
        }
        if (Face == 0) { In.Timing = FaceTimingInfo; }
    }
    OutCompute = [In = MoveTemp(In)]() mutable { return ComputeFrame(MoveTemp(In)); };
    return true;
}

// A face is an image record (RS ADR-0040 step 3), as any sensor's image: the sinks the frame was captured under take
// it, in the face's own channel. Test: RealisticSensors.Sink.RecordsFromCubeFrame.
FSensorFrameOutput USceneCaptureCubeSensor::ComputeFrame(FCubeFrameInput&& In)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Cube_ComputeFrame);
    FSensorFrameOutput Out;
    Out.Timing = MoveTemp(In.Timing);
    if (!In.Outputs.IsValid())
    {
        return Out;   // no image; the frame's metadata still goes out
    }
    for (int32 Face = 0; Face < NumFaces; ++Face)
    {
        TArray<FColor> Pixels;
        if (!ensureMsgf(FSensorAsyncReadback::ConvertToColor(In.Faces[Face], Pixels), TEXT("GatherFrame let a short face through")))
        {
            continue;
        }
        FSensorFrameRecord& Image = Out.Records.Emplace_GetRef(FSensorPayload::MakeLdr(MoveTemp(Pixels)));
        // Channel per face: e.g., "cubemap_PosX", "cubemap_NegX"
        Image.Channel = FString::Printf(TEXT("%s_%s"), *In.Outputs.Subfolder, FaceNames[Face]);
        Image.Extension = In.Outputs.GetExtension();
        Image.Encoding = ESensorPixelEncoding::Bgra8Color;
        Image.Format = In.Outputs.Format;
        Image.Quality = In.Outputs.Quality;
        // The raster the pixels landed at, whatever FaceResolution says by now.
        Image.Raster = FIntPoint(In.Faces[Face].Width, In.Faces[Face].Height);
        // TODO(scope): a face's record carries NO camera. Each face is a pinhole of its own — square,
        // 90 degrees, fx = fy = cx = cy = FaceResolution / 2, turned by FaceRotations[Face] — and
        // it could be stated per face (FSensorCameraIntrinsics), so that a sink could publish a camera
        // beside each face. Unset until that is decided: the sensor as configured is not one camera
        // (its sensor_config.json says "projection": "cubemap").
    }
    return Out;
}

void USceneCaptureCubeSensor::DeliverFrameMetadata(const FSensorFrameOutput& Output, TArray<FString>&& OutputFiles)
{
    Pipeline.EmitFrameMetadata(Output.Timing, OutputFiles,
        [this, &Output](FSensorMetadataBuilder& Builder) { PopulateFrameMetadata(Output.Timing, Builder); });
}

void USceneCaptureCubeSensor::OnFrameDelivered(const FSensorFrameOutput& Output)
{
    ++FramesExported;
}

// ============================================================================
// Metadata
// ============================================================================

FSensorWarmup USceneCaptureCubeSensor::ComputeWarmup() const
{
    // 0 (ADR-0034 "Coverage": always both keys), MEASURED 2026-10-05 with bUsingLumen = false: on
    // S12_Radiometry, Manual captures of a static scene, frames 0..5 were the same bytes on all
    // six faces — when frame 0 was the sensor's first capture ever, and after a takeover.
    // TODO(rs-recorder): with Lumen (the default) still UNMEASURED: the faces are LDR
    // final-colour captures that then keep a view state, and the RGB sensor's note applies
    // (UCameraSensorBase::ComputeWarmup).
    return FSensorWarmup();
}

void USceneCaptureCubeSensor::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Super::PopulateConfigMetadata(Builder);

    // The two fields every camera config carries and this one lacked (the cube is a USensorBase).
    // `landscape_grass` (RS ADR-0036): the world recorder builds grass around a session's cube as
    // around its cameras, so the record follows the camera base's rule — one function for both.
    // `projection`: the cameras say "perspective" or "orthographic", the model `intrinsics` /
    // `ortho` then describe. A cube is neither: six perspective faces of 90 degrees that tile the
    // sphere, described by `face_intrinsics` and `faces` below. It says "cubemap", so a reader
    // that dispatches on `projection` does not take this config for one pinhole camera.
    // Test: RealisticSensors.LandscapeGrass.CubeConfigCarriesGrassAndProjection.
    Builder.AddCustomField(TEXT("landscape_grass"), FSensorInterfaceUtils::GetLandscapeGrassRecord(this));
    Builder.AddCustomField(TEXT("projection"), FString(TEXT("cubemap")));

    Builder.AddCustomField(TEXT("face_resolution"), static_cast<int64>(FaceResolution));
    Builder.AddCustomField(TEXT("fov_deg"), 90.0);
    Builder.AddCustomField(TEXT("num_faces"), static_cast<int64>(NumFaces));

    // Intrinsics (same for all faces: 90 deg FOV, square)
    float FocalLength = static_cast<float>(FaceResolution) * 0.5f;  // tan(45) = 1
    float CenterPixel = static_cast<float>(FaceResolution) * 0.5f;

    TSharedPtr<FJsonObject> IntrinsicsObj = MakeShared<FJsonObject>();
    IntrinsicsObj->SetNumberField(TEXT("fx"), FocalLength);
    IntrinsicsObj->SetNumberField(TEXT("fy"), FocalLength);
    IntrinsicsObj->SetNumberField(TEXT("cx"), CenterPixel);
    IntrinsicsObj->SetNumberField(TEXT("cy"), CenterPixel);
    IntrinsicsObj->SetNumberField(TEXT("width"), FaceResolution);
    IntrinsicsObj->SetNumberField(TEXT("height"), FaceResolution);
    Builder.AddCustomObject(TEXT("face_intrinsics"), IntrinsicsObj);

    // Per-face info
    TArray<TSharedPtr<FJsonValue>> FacesArray;
    for (int32 Face = 0; Face < NumFaces; ++Face)
    {
        TSharedPtr<FJsonObject> FaceObj = MakeShared<FJsonObject>();
        FaceObj->SetStringField(TEXT("name"), FaceNames[Face]);
        FaceObj->SetStringField(TEXT("subfolder"),
            FString::Printf(TEXT("%s_%s"), *Outputs.Subfolder, FaceNames[Face]));

        const FRotator& Rot = FaceRotations[Face];
        TSharedPtr<FJsonObject> RotObj = MakeShared<FJsonObject>();
        RotObj->SetNumberField(TEXT("pitch"), Rot.Pitch);
        RotObj->SetNumberField(TEXT("yaw"), Rot.Yaw);
        RotObj->SetNumberField(TEXT("roll"), Rot.Roll);
        FaceObj->SetObjectField(TEXT("rotation_offset"), RotObj);

        FacesArray.Add(MakeShared<FJsonValueObject>(FaceObj));
    }
    Builder.GetJsonObject()->SetArrayField(TEXT("faces"), FacesArray);

    // Output config
    TSharedPtr<FJsonObject> OutputObj = MakeShared<FJsonObject>();
    OutputObj->SetBoolField(TEXT("enabled"), Outputs.bEnabled);
    OutputObj->SetStringField(TEXT("base_subfolder"), Outputs.Subfolder);
    OutputObj->SetStringField(TEXT("format"), UEnum::GetValueAsString(Outputs.Format));
    Builder.AddCustomObject(TEXT("output"), OutputObj);
}
