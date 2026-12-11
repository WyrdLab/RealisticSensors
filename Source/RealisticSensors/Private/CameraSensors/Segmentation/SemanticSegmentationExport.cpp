// USemanticSegmentationSensor's capture and export path: the stencil draws (RS ADR-0052), the instance map
// sidecar, the frame's gather (game thread) and computing (frame worker: class id extraction or lookup, colorization,
// the instance image, packing), metadata.

#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Core/RsJson.h"   // RS::Json::Serialize — every RS JSON writer goes through it
#include "Control/LandscapeGrassControl.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorMetadata.h"
#include "Core/LogCategories.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShared.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"   // RS_Seg_* Insights scopes
#include "Core/PixelParallel.h"   // RS::ForEachPixelParallel — the per-pixel loops
#include "Core/PixelProcessingUtils.h"   // FPixelProcessingUtils::ViewHdr32f
#include "Core/RecycledArrays.h"   // RS::RecycledArrays — the images (testbed perf 4 step 2)
#include "Misc/ScopeExit.h"
#include <atomic>   // the two-draw check's mismatch count (MakeLookupImages)

namespace
{
    /** A landed segmentation pass (class or instance), read where it landed: each pixel is the FLinearColor
     *  FSensorAsyncReadback::ConvertToLinear puts in its array, made one pixel at a time instead of a widened copy of
     *  the whole picture (testbed perf 4 step 2). */
    struct FLandedHdrPixels
    {
        /** Hdr16f: the halves as they landed; null for Hdr32f. */
        const FFloat16Color* Half = nullptr;
        /** Hdr32f: the floats as they landed (FPixelProcessingUtils::ViewHdr32f). */
        TConstArrayView<FLinearColor> Full;
        int32 Num = 0;

        /** @param Frame  The pass as it landed; it must outlive this.
         *  @return false when Frame is not an HDR frame of Width * Height pixels: ConvertToLinear's checks, the same
         *          frames refused. */
        bool Bind(const FSensorReadbackFrame& Frame)
        {
            if (FPixelProcessingUtils::ViewHdr32f(Frame, Full))
            {
                Num = Full.Num();
                return true;
            }
            const int32 NumPixels = Frame.Width * Frame.Height;
            if (Frame.Format != ESensorReadbackFormat::Hdr16f || Frame.Bytes.Num() != NumPixels * static_cast<int32>(sizeof(FFloat16Color)))
            {
                return false;
            }
            // The cast ConvertToLinear makes (FFloat16Color is four FFloat16, 2-byte aligned, read where they landed).
            Half = reinterpret_cast<const FFloat16Color*>(Frame.Bytes.GetData());
            Num = NumPixels;
            return true;
        }

        /** Pixel i as ConvertToLinear widens it.
         *  Ref: FLinearColor(const FFloat16Color&) is the call ConvertToLinear makes per pixel (SensorAsyncReadback.cpp);
         *  in UE 5.8 it is `*this = C.GetFloats()` (Core/Private/Math/Color.cpp:69-72), FPlatformMath::VectorLoadHalf
         *  of the four halves (Core/Public/Math/Float16Color.h:73-78). Calling the same constructor gives the same four
         *  floats, so the same R, G and B; no other half-to-float conversion is used. */
        FLinearColor operator[](int32 i) const
        {
            return Half ? FLinearColor(Half[i]) : Full[i];
        }
    };

    /** The 8-bit value a segmentation material wrote as V / 255: RoundToInt(Clamp(V * 255, 0, 255)), the expression
     *  the class stencil and the instance decode have always used. */
    FORCEINLINE uint8 DecodeUnitChannel(float V)
    {
        return static_cast<uint8>(FMath::RoundToInt(FMath::Clamp(V * 255.0f, 0.0f, 255.0f)));
    }
}

// ============================================================================
// The stencil draws (RS ADR-0052)
// ============================================================================

bool USemanticSegmentationSensor::CutsCameraOnEveryRender() const
{
    // The first render is the class pass: the lit scene, of which the image keeps only the
    // stencil post-process material's per-pixel class id (with instances: the low byte of each
    // pixel's number) — anti-aliasing is off (SetRecommendedDefaults), and the lit history a cut
    // restarts never reaches the image. A second draw (a world drawn twice) is a cut too, with the
    // same state (CapturePasses), so both bytes of a number come from pictures made under the same
    // conditions. Until 2026-11-20 it was not cut, and on a consumer's trees it read 0 where the
    // first read the tree (RS ADR-0052, decision 9).
    // NOTE: with a second render the cut is more than a first-frame matter (measured on the swap's
    // instance pass, which drew only the labelled components): without it the class pass draws an
    // unlabeled primitive once and culls it from its second capture on (the engine's rule for a
    // primitive with no readable occlusion result: UCameraSensorBase::RenderCapturePass), and
    // labeled objects showed through whatever stood in front of them, in every frame of a session.
    return true;
}

void USemanticSegmentationSensor::ApplyLightingOffCaptureState(FEngineShowFlags& Flags, FPostProcessSettings& Settings)
{
    Flags.SetLighting(false);
    Flags.SetDeferredLighting(false);
    Flags.SetDynamicShadows(false);
    Flags.SetContactShadows(false);
    Flags.SetCapsuleShadows(false);
    Flags.SetRayTracedDistanceFieldShadows(false);
    Flags.SetLightFunctions(false);
    Flags.SetLightShafts(false);
    Flags.SetGlobalIllumination(false);
    Flags.SetLumenGlobalIllumination(false);
    Flags.SetLumenReflections(false);
    Flags.SetReflectionEnvironment(false);
    Flags.SetScreenSpaceReflections(false);
    Flags.SetAmbientOcclusion(false);
    Flags.SetScreenSpaceAO(false);
    Flags.SetDistanceFieldAO(false);
    Flags.SetSkyLighting(false);
    Flags.SetFog(false);
    Flags.SetVolumetricFog(false);
    Flags.SetAtmosphere(false);
    Flags.SetCloud(false);

    // The show flags do not stop Lumen: the view's methods come from the post-process settings
    // (ApplyLumenSettings sets Lumen for bUsingLumen, the class default).
    Settings.bOverride_DynamicGlobalIlluminationMethod = true;
    Settings.DynamicGlobalIlluminationMethod = EDynamicGlobalIlluminationMethod::None;
    Settings.bOverride_ReflectionMethod = true;
    Settings.ReflectionMethod = EReflectionMethod::None;
}

bool USemanticSegmentationSensor::ReadsOnlyDepthAndStencil(const UMaterialInterface* Material)
{
    if (!Material)
    {
        return false;
    }
    const FMaterialResource* Resource = Material->GetMaterialResource(GMaxRHIShaderPlatform);
    const FMaterialShaderMap* ShaderMap = Resource ? Resource->GetGameThreadShaderMap() : nullptr;
    if (!ShaderMap || ShaderMap->GetUserSceneTextureInputs().Num() > 0)
    {
        return false;
    }
    for (uint32 TexId = 0; TexId < PPI_UserSceneTexture0; ++TexId)
    {
        if (TexId != PPI_SceneDepth && TexId != PPI_CustomDepth && TexId != PPI_CustomStencil
            && ShaderMap->UsesSceneTexture(TexId))
        {
            return false;
        }
    }
    return true;
}

void USemanticSegmentationSensor::CapturePasses(const FSensorTimingInfo& CaptureTimingInfo)
{
    // Both renders draw with the lighting off (ApplyLightingOffCaptureState: what the images read).
    // The component's own state is put back after them, so the properties, the config record
    // (show_flag_settings is ShowFlagSettings, untouched here) and a later change are as authored.
    // NOTE: the view is built from these at CaptureScene, on this thread (FScene::
    // UpdateSceneCaptureContents), so a change scoped to the renders reaches them and nothing else.
    // NOTE: only when the stencil material reads nothing lighting can change (ReadsOnlyDepthAndStencil,
    // asked every capture: the material can be swapped, and its shaders can still be compiling). The
    // shipped material's debug view -- its static switch that colours the unlabelled world with the lit
    // scene, PPI_PostProcessInput0 -- and a user's material that reads the scene colour keep the full
    // lit class render, as before perf 3a.
    const FEngineShowFlags SavedShowFlags = ShowFlags;
    const FPostProcessSettings SavedPostProcess = PostProcessSettings;
    UTextureRenderTarget2D* const SavedTarget = TextureTarget;
    if (ReadsOnlyDepthAndStencil(Config.StencilMaterial))
    {
        ApplyLightingOffCaptureState(ShowFlags, PostProcessSettings);
    }

    // The frame's draws, as RecordFrameSettings recorded them just before (FSegFrameSettings::InstanceDraws; RS
    // ADR-0052, the design's C3: 0 whenever this sensor is not one of the world's instance readers).
    const int64 Frame = CaptureTimingInfo.FrameNumber;
    const FSegCapturedFrame* Entry = CapturedFrames.Find(Frame);
    USensorWorldSubsystem* Subsystem = GetWorld() ? GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (Entry && Entry->Settings.InstanceDraws > 0 && Subsystem
        && Entry->Tables.InstanceTables != Subsystem->GetInstanceTables())
    {
        // The frame's tables and the loan list must be of ONE label generation: the lend writes the list of the world's
        // current tables. Nothing between RecordFrameSettings and here relabels, so this is a guard: the frame is
        // recorded again at the generation the lend will write.
        CaptureFrame(Frame);
        Entry = CapturedFrames.Find(Frame);
    }
    const int32 Draws = Entry ? Entry->Settings.InstanceDraws : 0;

    if (Draws == 0 || !Subsystem)
    {
        Super::CapturePasses(CaptureTimingInfo);   // at rest: the stencils hold classes
    }
    else
    {
        // ONE game-thread function, from the lend to the return: nothing ticks, traces or draws in between, and each
        // stencil write and each render is a render command queued in call order, so the render thread sees this
        // sensor's loan, its draws and the return before any other sensor draws or a LiDAR traces. Both draws use the
        // class render's state: no show-only list, no material change. Every exit returns the loan (the scope guard).
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_StencilDraws);
        ON_SCOPE_EXIT { Subsystem->ReturnLentStencils(); };
        const bool bLent = Subsystem->LendInstanceStencils(ERsInstanceByte::Low);
        ensureMsgf(bLent, TEXT("SemanticSegmentationSensor %s: frame %lld was recorded with %d draw(s) and the world lent "
            "nothing"), *GetSensorName(), Frame, Draws);
        Super::CapturePasses(CaptureTimingInfo);   // the class target: the low byte of each number
        if (Draws == 2 && InstanceRT && InstanceAsyncReadback)
        {
            Subsystem->LendInstanceStencils(ERsInstanceByte::High);
            TextureTarget = InstanceRT;
            RenderCapturePass();   // a cut like the first: CutsCameraOnEveryRender (RS ADR-0052, decision 9)
            TextureTarget = SavedTarget;
            EnqueueSlotReadback(*InstanceAsyncReadback, InstanceRT, CaptureTimingInfo);
        }
    }

    ShowFlags = SavedShowFlags;
    PostProcessSettings = SavedPostProcess;
    TextureTarget = SavedTarget;
}

// ============================================================================
// Instance Map Export (sidecar JSON)
// ============================================================================

void USemanticSegmentationSensor::ExportInstanceMap()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_ExportInstanceMap);
    // An empty map is still a map: "no instances in this session" must be readable as
    // such, not confused with a map that was never written.

    TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();

    // Schema 2 splits identity into per-component instances[] and per-actor actors[].
    // Declared, not inferred: a consumer must be able to tell WHICH unit a pixel's ID
    // names without pattern-matching the file's shape.
    Root->SetNumberField(TEXT("schema_version"), 2);
    Root->SetStringField(TEXT("instance_method"), TEXT("stencil_draws"));   // RS ADR-0052
    Root->SetStringField(TEXT("instance_unit"), TEXT("component"));
    Root->SetNumberField(TEXT("instance_count"), InstanceMap.Num());
    Root->SetNumberField(TEXT("actor_count"), ActorMap.Num());

    // Encoding documentation
    TSharedPtr<FJsonObject> Encoding = MakeShared<FJsonObject>();
    Encoding->SetStringField(TEXT("R"), TEXT("class_id"));
    Encoding->SetStringField(TEXT("G"), TEXT("instance_id_high"));
    Encoding->SetStringField(TEXT("B"), TEXT("instance_id_low"));
    Encoding->SetStringField(TEXT("decode"), TEXT("instance_id = G * 256 + B"));
    Root->SetObjectField(TEXT("encoding"), Encoding);

    // Lambda: write a transform as {location, rotation, scale}
    auto WriteTransform = [](const TSharedPtr<FJsonObject>& Parent, const FString& Key,
                             const FTransform& Xform)
    {
        TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();

        const FVector Loc = Xform.GetLocation();
        TArray<TSharedPtr<FJsonValue>> LocArr;
        LocArr.Add(MakeShared<FJsonValueNumber>(Loc.X));
        LocArr.Add(MakeShared<FJsonValueNumber>(Loc.Y));
        LocArr.Add(MakeShared<FJsonValueNumber>(Loc.Z));
        Obj->SetArrayField(TEXT("location"), LocArr);

        const FRotator Rot = Xform.Rotator();
        TArray<TSharedPtr<FJsonValue>> RotArr;
        RotArr.Add(MakeShared<FJsonValueNumber>(Rot.Pitch));
        RotArr.Add(MakeShared<FJsonValueNumber>(Rot.Yaw));
        RotArr.Add(MakeShared<FJsonValueNumber>(Rot.Roll));
        Obj->SetArrayField(TEXT("rotation"), RotArr);

        // Scale — needed to turn the unscaled bounding_box_local into a world-size
        // oriented box (world_extent = |scale| * local extent).
        const FVector Scl = Xform.GetScale3D();
        TArray<TSharedPtr<FJsonValue>> SclArr;
        SclArr.Add(MakeShared<FJsonValueNumber>(Scl.X));
        SclArr.Add(MakeShared<FJsonValueNumber>(Scl.Y));
        SclArr.Add(MakeShared<FJsonValueNumber>(Scl.Z));
        Obj->SetArrayField(TEXT("scale"), SclArr);

        Parent->SetObjectField(Key, Obj);
    };

    // --- actors[]: grouping + whole-object geometry ---
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* Subsystem =
        World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;

    TArray<TSharedPtr<FJsonValue>> ActorsArray;
    for (const auto& Pair : ActorMap)
    {
        const FSegActorInfo& ActorInfo = Pair.Value;

        TSharedPtr<FJsonObject> ActorObj = MakeShared<FJsonObject>();
        ActorObj->SetNumberField(TEXT("actor_id"), ActorInfo.ActorID);
        ActorObj->SetStringField(TEXT("actor_name"), ActorInfo.ActorName);
        ActorObj->SetNumberField(TEXT("registered_frame"), ActorInfo.RegisteredFrame);

        WriteTransform(ActorObj, TEXT("initial_transform"), ActorInfo.InitialTransform);

        TArray<TSharedPtr<FJsonValue>> ExtArr;
        ExtArr.Add(MakeShared<FJsonValueNumber>(ActorInfo.BoundingBoxExtent.X));
        ExtArr.Add(MakeShared<FJsonValueNumber>(ActorInfo.BoundingBoxExtent.Y));
        ExtArr.Add(MakeShared<FJsonValueNumber>(ActorInfo.BoundingBoxExtent.Z));
        ActorObj->SetArrayField(TEXT("bounding_box_extent"), ExtArr);

        // Local (unrotated, unscaled) box — static segmented actors live only here, so
        // they need the oriented-box source too (TrackedActors never sees them).
        FSensorExportUtils::WriteLocalBoundingBoxJson(ActorObj, ActorInfo.BoundingBoxLocal);

        TArray<TSharedPtr<FJsonValue>> OwnedArr;
        for (const uint32 InstanceID : ActorInfo.InstanceIDs)
        {
            OwnedArr.Add(MakeShared<FJsonValueNumber>(InstanceID));
        }
        ActorObj->SetArrayField(TEXT("instance_ids"), OwnedArr);

        // The frames this actor was actually OBSERVED in the TrackedActors stream. Not the
        // same question as registered_frame — registration is deferred a tick and capture
        // warms up — and not the same as periods, which are about when the instance IDs
        // were valid. Absent for an actor that never entered the stream at all (a static
        // actor is never RS_Track tagged; its pose is initial_transform above).
        int64 FirstTracked = 0, LastTracked = 0;
        if (Subsystem && Subsystem->GetTrackedFrameRange(ActorInfo.ActorName, FirstTracked, LastTracked))
        {
            TSharedPtr<FJsonObject> TrackedObj = MakeShared<FJsonObject>();
            TrackedObj->SetNumberField(TEXT("first"), static_cast<double>(FirstTracked));
            TrackedObj->SetNumberField(TEXT("last"), static_cast<double>(LastTracked));
            ActorObj->SetObjectField(TEXT("tracked_frames"), TrackedObj);
        }
        else
        {
            ActorObj->SetField(TEXT("tracked_frames"), MakeShared<FJsonValueNull>());
        }

        // Active intervals. Usually one; more than one means the actor was untagged and
        // re-tagged, which keeps the same actor_id on purpose.
        TArray<TSharedPtr<FJsonValue>> PeriodsArr;
        for (const FSegActorPeriod& Period : ActorInfo.Periods)
        {
            TSharedPtr<FJsonObject> PeriodObj = MakeShared<FJsonObject>();
            PeriodObj->SetNumberField(TEXT("start_frame"), static_cast<double>(Period.StartFrame));
            if (Period.EndFrame >= 0)
            {
                PeriodObj->SetNumberField(TEXT("end_frame"), static_cast<double>(Period.EndFrame));
            }
            else
            {
                PeriodObj->SetField(TEXT("end_frame"), MakeShared<FJsonValueNull>());
            }
            if (Period.EndReason.IsEmpty())
            {
                PeriodObj->SetField(TEXT("end_reason"), MakeShared<FJsonValueNull>());
            }
            else
            {
                PeriodObj->SetStringField(TEXT("end_reason"), Period.EndReason);
            }
            PeriodsArr.Add(MakeShared<FJsonValueObject>(PeriodObj));
        }
        ActorObj->SetArrayField(TEXT("periods"), PeriodsArr);

        ActorsArray.Add(MakeShared<FJsonValueObject>(ActorObj));
    }
    Root->SetArrayField(TEXT("actors"), ActorsArray);

    // --- instances[]: exactly what a pixel's ID resolves to ---
    TArray<TSharedPtr<FJsonValue>> InstancesArray;
    for (const auto& Pair : InstanceMap)
    {
        const FInstanceInfo& Info = Pair.Value;

        TSharedPtr<FJsonObject> EntryObj = MakeShared<FJsonObject>();
        EntryObj->SetNumberField(TEXT("instance_id"), Info.InstanceID);
        EntryObj->SetNumberField(TEXT("actor_id"), Info.ActorID);
        EntryObj->SetNumberField(TEXT("class_id"), Info.ClassID);
        EntryObj->SetStringField(TEXT("class_name"), Info.ClassName);
        // The part's own class and its owner's (RS ADR-0052): class_id is what the mesh shows (its actor's class under
        // an actor tag); part_class_id its own tag's (its actor's when it has none); owner_class_id the actor tag's,
        // null when the actor carries none. Keys only added: schema_version stays 2.
        EntryObj->SetNumberField(TEXT("part_class_id"), Info.PartClassID);
        EntryObj->SetStringField(TEXT("part_class_name"), Info.PartClassName);
        if (Info.bOwnerTagged)
        {
            EntryObj->SetNumberField(TEXT("owner_class_id"), Info.OwnerClassID);
            EntryObj->SetStringField(TEXT("owner_class_name"), Info.OwnerClassName);
        }
        else
        {
            EntryObj->SetField(TEXT("owner_class_id"), MakeShared<FJsonValueNull>());
            EntryObj->SetField(TEXT("owner_class_name"), MakeShared<FJsonValueNull>());
        }
        EntryObj->SetNumberField(TEXT("registered_frame"), Info.RegisteredFrame);
        EntryObj->SetStringField(TEXT("component_name"), Info.ComponentName);

        // The component's own box, in COMPONENT space. relative_transform carries it
        // into the actor's frame; the actor's per-frame pose carries that into the world.
        FSensorExportUtils::WriteLocalBoundingBoxJson(EntryObj, Info.BoundingBoxLocal);
        WriteTransform(EntryObj, TEXT("relative_transform"), Info.RelativeTransform);

        InstancesArray.Add(MakeShared<FJsonValueObject>(EntryObj));
    }
    Root->SetArrayField(TEXT("instances"), InstancesArray);

    // Serialize and export
    FString JsonString = RS::Json::Serialize(Root.ToSharedRef());

    // NOTE: a SYNCHRONOUS record. This file is rewritten in place, and two queued writes of
    // one path used to race on the thread pool — call order was not write order. Measured
    // 2026-09-24 (takeover test): a spawn's and a destroy's rewrite queued within one tick,
    // the destroy's failed ("Failed to export ... instance_map.json") and the file kept the
    // spawn-time state, so a destroyed actor read as still active. The file sink now orders
    // writes per path; synchronous delivery stays because the retry below needs the outcome
    // of THIS write. Size is scene-dependent (one entry per instance and per actor); events
    // are batched to at most one write per tick by FlushDeferredMetadata.
    FSensorOutputRecord MapRecord = FSensorOutput::MakeSidecarRecord(
        *this, TEXT("instance_map"), TEXT("json"), FSensorPayload::MakeText(MoveTemp(JsonString)));
    MapRecord.bSynchronous = true;
    if (PendingMap.IsSet() && PendingMap->ExportBasePath != MapRecord.ExportBasePath)
    {
        // A map for ANOTHER folder never landed. Last attempt, then it is superseded and
        // the failure count restarts for the new file.
        if (!TryWritePendingMap())
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SemanticSegmentationSensor: %s was never written (%d failed attempt(s)); "
                     "superseded by %s"),
                *DescribeMap(*PendingMap), MapWriteFailures, *DescribeMap(MapRecord));
            MapWriteFailures = 0;
        }
    }
    PendingMap = MoveTemp(MapRecord);
    bInstanceMapDirty = false;
    bool bWroteFile = false;
    if (!TryWritePendingMap(&bWroteFile) || !bWroteFile)
    {
        return;   // a file failure (kept for retry), or no file sink listed: nothing to report
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("SemanticSegmentationSensor: Exported instance_map.json (schema 2, %d instances "
             "across %d actors, unit=component)"),
        InstanceMap.Num(), ActorMap.Num());
}

FString USemanticSegmentationSensor::DescribeMap(const FSensorOutputRecord& MapRecord)
{
    return FString::Printf(TEXT("%s in %s"), *MapRecord.GetRelativeFilePath(), *MapRecord.ExportBasePath);
}

bool USemanticSegmentationSensor::TryWritePendingMap(bool* bOutWroteFile)
{
    if (bOutWroteFile)
    {
        *bOutWroteFile = false;
    }
    if (!PendingMap.IsSet())
    {
        return true;
    }
    // NOTE: every frame gathered before this write goes to the sinks first. The in-tick export emitted a frame when
    // it was gathered, so a map written after that gather (the tick flush, an event, a retry, a session start or end,
    // teardown) came after the frame's records; on the frame worker they would follow it one capture later. Waiting
    // here keeps the map between the same frames as before. Writes are rare (lifecycle events): a World sensor with a
    // tick flush (HasTickFlush) batches its events into at most one write per tick, while a Group or Manual sensor
    // writes once per event (the DEBT in MarkInstanceMapDirty, SemanticSegmentationSensor.cpp), so K events in one
    // tick there flush the worker K times.
    // Test: RealisticSensors.Segmentation.OnWorker.InstanceMapAfterGatheredFrames.
    FlushFrameWorker();
    // The retry below is a FILE retry: it follows the file sink's own result. With "files"
    // absent from the list there is no file to retry or report; another sink's refusal is
    // counted and logged by FSensorOutput, never retried or reported as a file failure.
    const FSensorEmitResult Result = FSensorOutput::Emit(*this, *PendingMap);
    if (Result.WasRefusedBy(FName(RS::FileSinkName)))
    {
        // Kept, and retried by the flush at most once per interval. While records are open
        // that retry re-serializes the current state; after a session end it retries THIS
        // snapshot, the session's final map. One Error per failure streak — a locked file
        // would otherwise log every tick.
        // NOTE: a retry re-delivers to EVERY sink in the list, including any that took it the
        // first time; the map is a whole-state snapshot, so a second delivery is idempotent.
        if (MapWriteFailures == 0)
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SemanticSegmentationSensor: Failed to write %s; retrying at most once per %.0f s"),
                *DescribeMap(*PendingMap), MapWriteRetryInterval_s);
        }
        ++MapWriteFailures;
        NextMapWriteRetry_s = RS::RetryNowSeconds() + MapWriteRetryInterval_s;
        if (bSessionRecordsOpen)
        {
            bInstanceMapDirty = true;
        }
        return false;
    }
    if (bOutWroteFile)
    {
        *bOutWroteFile = Result.WasAcceptedBy(FName(RS::FileSinkName));
    }
    if (MapWriteFailures > 0)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SemanticSegmentationSensor: %s written after %d failed attempt(s)"),
            *DescribeMap(*PendingMap), MapWriteFailures);
        MapWriteFailures = 0;
    }
    PendingMap.Reset();
    return true;
}

// ============================================================================
// The frame worker: gather (game thread), compute (pool thread), deliver (the base)
// ============================================================================

namespace
{
    /** Whether one of Outputs is a valid output of Type. */
    bool HasValidOutputOfType(const TArray<FSemanticOutputConfig>& Outputs, ESemanticOutputType Type)
    {
        return Outputs.ContainsByPredicate([Type](const FSemanticOutputConfig& O) { return O.IsValid() && O.OutputType == Type; });
    }
}

bool USemanticSegmentationSensor::PollInstancePassForFrame(int64 Frame, FSensorReadbackFrame& OutFrame,
    FSensorTimingInfo& OutTimingInfo)
{
    return InstanceAsyncReadback && InstanceAsyncReadback->PollRawForFrame(Frame, OutFrame, OutTimingInfo) ==
        FSensorAsyncReadback::EFramePollVerdict::Matched;
}

bool USemanticSegmentationSensor::GatherFrame(const FReadbackFrame& Frame, FCameraFrameCompute& OutCompute)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_GatherFrame);
    FSegFrameInput In;
    // NOTE: the readback queues are live state, polled on the game thread (a poll issues render commands): the polls
    // stay here. They hand the landed bytes over unconverted (moved out of the copy's buffer); the worker converts.
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_PollClassPass);
        if (!IsAsyncReadbackEnabled() || !PollAsyncRawFrameForFrame(Frame.Frame, In.ClassPass, In.Timing))
        {
            return true;   // nothing landed for it: counted as exported, as it always was
        }
    }
    if (!In.ClassPass.IsHDR())
    {
        // The HDR poll the in-tick export made refused such a payload (its size is an LDR one's): so is this.
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SemanticSegmentationSensor %s: frame %lld's class pass came back as LDR pixels - not delivered"),
            *GetSensorName(), Frame.Frame);
        return true;
    }

    // NOTE: the frame's tables and settings are the ones taken at its CAPTURE (RecordFrameSettings -> CaptureFrame),
    // not the live ones. A tracked actor released or registered between the capture and this gather changes the live
    // tables: read here, a released actor's pixels decoded as a raw class with no instance
    // (RealisticSensors.Segmentation.FrameTables.*, red on the export-time read). The frame's Outputs and its instance
    // switch come with them, for the same reason (RealisticSensors.Segmentation.CaptureTimeSettings.*). They move
    // into the frame's computing: it reads nothing of the sensor.
    if (!CapturedFrames.Take(In.Timing.FrameNumber, In.Captured))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SemanticSegmentationSensor %s: frame %lld has no capture-time tables and settings; not exported "
                 "(decoding it with the live ones could give it another frame's meanings and outputs)"),
            *GetSensorName(), In.Timing.FrameNumber);
        return false;   // lost, not exported (RealisticSensors.Segmentation.RefusedFrameIsLost)
    }
    In.Raster = GetFrameRaster(In.Timing);
    // NOTE: the live view (the switch and the target as they are now), read here on the game thread: it decides only
    // whether the colorized image is made for the upload, never what any output holds.
    In.bVisualize = bEnableVisualizationRT && VisualizationRT;

    if (In.Captured.Settings.InstanceDraws == 2)
    {
        // A frame drawn twice: its second picture holds the high byte of every pixel's number, and without it no class
        // can be read (half a number names another mesh). It is a REQUIRED part of the frame (the owner's answer to the
        // stage 2 design, question 4): the rendezvous decided the frame only with it landed, waiting up to the long
        // bound, and a frame that lost it was dropped whole there. Polled for exactly this frame, inside its gather
        // (the rendezvous discards what its export did not poll).
        FSensorTimingInfo SecondTiming;
        FSensorReadbackFrame SecondPass;
        bool bSecondLanded = false;
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_PollInstancePass);
            bSecondLanded = Frame.Has(TEXT("instance"))
                && PollInstancePassForFrame(In.Timing.FrameNumber, SecondPass, SecondTiming) && SecondPass.IsHDR();
        }
        if (!bSecondLanded)
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SemanticSegmentationSensor %s: frame %lld was drawn twice and its second picture is not there; not "
                     "exported (its class picture cannot be read from half of each number)"),
                *GetSensorName(), In.Timing.FrameNumber);
            return false;   // lost, not exported (counted as refused at export)
        }
        In.InstancePass = MoveTemp(SecondPass);
    }

    OutCompute = [In = MoveTemp(In)]() mutable { return ComputeFrame(MoveTemp(In)); };
    return true;
}

FCameraFrameOutput USemanticSegmentationSensor::ComputeFrame(FSegFrameInput&& In)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_ComputeFrame);
    FCameraFrameOutput Out;
    Out.Timing = MoveTemp(In.Timing);
    const FSegFrameTables& Tables = In.Captured.Tables;
    const FSegFrameSettings& FrameSettings = In.Captured.Settings;

    // NOTE: every image below is a per-pixel function of the RESOLVED class, and the resolve was a
    // per-pixel call (a TMap find, GetWorld, GetSubsystem and the registry's TMap find): segmentation
    // was ~34 ms of game thread a frame at 640x480 and ~110 ms at 1024x1024, scaling with the pixel
    // count (testbed perf phase B, 2026-11-12). The 256 answers are taken once per frame and the loops
    // index them (in parallel chunks: each pixel is its own). Measured after (same sets, S09_Outdoor): a
    // dual-pass sensor's capture 116 -> 22 ms at 1024x1024 and 36 -> 5.5 ms at 640x480; what is left is
    // mostly the readback widen and the polls. Output byte-identical
    // (RealisticSensors.Segmentation.PixelResolve.*, and a capture A/B).
    // 2026-11-14 (testbed perf 3d step 5): the 256 answers are the frame's tables, taken at capture; these loops and
    // the widen run here, on the frame worker, and the polls hand the landed bytes over on the game thread. Its capture
    // A/B (the testbed's fix3d runs): sessions identical to the reference pool in both recording modes.
    // 2026-11-15 (testbed perf 4 step 2): no widened copy of either pass. The class pass's stencils and the dual-pass
    // decode read the landed bytes where they are, each pixel widened by the call the widen made
    // (FLandedHdrPixels): at 1024x1024 a 16 MB FLinearColor array per pass a frame was made, read for one to three
    // channels and freed (traced after step 1: RS_Readback_WidenToLinear and RS_Seg_FreeClassPassWiden). Output
    // byte-identical: RealisticSensors.Segmentation.InPlace.* (every half bit pattern, the Hdr32f rounding edges,
    // whole frames against the old computation written out).
    // 2026-11-15, the same step: the stencil, the class-id image, the colorized image and the single-pass instance
    // image were four walks of the picture, through a separate 1 MB stencil array (RS_Seg_ExtractClassIDs,
    // RS_Seg_PrepareClassIDPixels, RS_Seg_Colorize, RS_Seg_GenerateInstancePixels); now one (MakeClassPassImages),
    // each pixel's images still a function of that pixel alone, and the stencil array is made only for the dual-pass
    // decode, which masks by it. Output byte-identical: the same tests.
    // 2026-11-18 (RS ADR-0052): the single-pass instance image, the dual-pass decode and the stencil array are gone; a
    // frame drawn at rest makes its class-id and colorized images in that one walk (MakeClassPassImages), a frame drawn
    // with instances all three in one walk of its own (MakeLookupImages).
    bool bNeedColorized = In.bVisualize;
    bool bNeedClassID = false;
    for (const FSemanticOutputConfig& OutputConfig : FrameSettings.Outputs)
    {
        if (OutputConfig.IsValid())
        {
            bNeedColorized |= OutputConfig.OutputType == ESemanticOutputType::Colorized;
            bNeedClassID |= OutputConfig.OutputType == ESemanticOutputType::ClassID;
        }
    }
    const bool bInstanceImage = FrameSettings.bEnableInstanceOutput
        && HasValidOutputOfType(FrameSettings.Outputs, ESemanticOutputType::InstanceID);
    // With instances (InstanceDraws 1 or 2, RS ADR-0052): every image is looked up from each pixel's number, in one
    // walk. At rest (0): the class pass's stencils through the frame's tables, and no instance image.
    const bool bLookup = FrameSettings.InstanceDraws > 0;

    // 2026-11-15 (testbed perf 4 step 2, second batch): each image and the stencil array is taken from the recycler of
    // whole-picture arrays where it is made (MakeClassPassImages, and since RS ADR-0052 MakeLookupImages: each writes
    // every element), so a frame writes into arrays an earlier one touched; an image moved into a payload goes back
    // when the payload goes, and what is left here (an image no output took) goes back at the end of this function.
    // Output byte-identical: RealisticSensors.Segmentation.InPlace.UnderPoisonedRecycler.
    // 2026-11-18: no stencil array is made any more (above); the images are taken as said.
    TArray<FColor> ColorizedPixels;
    TArray<FColor> ClassIDPixels;
    TArray<FColor> InstancePixels;
    const RS::RecycledArrays::TGiveOnExit<FColor> GiveImages{ &ColorizedPixels, &ClassIDPixels, &InstancePixels };
    if (bLookup)
    {
        // A frame drawn twice has its second picture (the gather refuses one without it); a frame drawn once has none.
        const FSensorReadbackFrame* SecondPass = FrameSettings.InstanceDraws == 2 && In.InstancePass.IsSet()
            ? &In.InstancePass.GetValue() : nullptr;
        int32 MismatchPixels = -1;
        if ((FrameSettings.InstanceDraws == 2 && !SecondPass)
            || !MakeLookupImages(In.ClassPass, SecondPass, FrameSettings.bDrawsChecked, Tables,
                bNeedColorized ? &ColorizedPixels : nullptr, bNeedClassID ? &ClassIDPixels : nullptr,
                bInstanceImage ? &InstancePixels : nullptr, MismatchPixels))
        {
            return Out;   // cannot happen: the gather handed over whole HDR frames of one raster
        }
        Out.Timing.InstanceDraws = FrameSettings.InstanceDraws;   // the frame's metadata says it (instance_draws)
        // RS ADR-0052 decision 15: a checked two-draw frame's count of pixels written unlabelled because its draws
        // disagree (instance_mismatch_pixels; OnFrameDelivered adds it to the session's account); -1, nothing written,
        // for a frame drawn once or not checked.
        Out.Timing.InstanceMismatchPixels = MismatchPixels;
    }
    else if (!MakeClassPassImages(In.ClassPass, Tables, bNeedColorized ? &ColorizedPixels : nullptr,
        bNeedClassID ? &ClassIDPixels : nullptr))
    {
        return Out;   // cannot happen: the gather handed over only a whole HDR frame
    }

    // The frame's images in the order of its capture-time outputs, each emitted at delivery with the frame's
    // capture-time identity and sink list (the base's FCameraFrameSettings): a frame goes wholly to the list it was
    // captured under, images and metadata alike. One payload per output TYPE, made at the first output of that type
    // and shared by every other (a payload is immutable; the sinks share it), and by the live view.
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_PackOutputs);
    TMap<ESemanticOutputType, FSensorPayloadRef> Payloads;
    for (const FSemanticOutputConfig& OutputConfig : FrameSettings.Outputs)
    {
        if (!OutputConfig.IsValid())
        {
            continue;
        }

        TArray<FColor>* SourcePixels = nullptr;
        ESensorPixelEncoding Encoding = ESensorPixelEncoding::None;
        switch (OutputConfig.OutputType)
        {
            case ESemanticOutputType::ClassID:
                SourcePixels = &ClassIDPixels;
                Encoding = ESensorPixelEncoding::SegClassId;
                break;

            case ESemanticOutputType::InstanceID:
            {
                if (!FrameSettings.bEnableInstanceOutput)
                {
                    // Skip - warning already logged at init
                    continue;
                }
                SourcePixels = &InstancePixels;
                Encoding = ESensorPixelEncoding::SegInstanceId;
                break;
            }

            case ESemanticOutputType::Colorized:
                SourcePixels = &ColorizedPixels;
                Encoding = ESensorPixelEncoding::Bgra8FalseColor;
                break;
        }

        const FSensorPayloadRef* Payload = Payloads.Find(OutputConfig.OutputType);
        if (!Payload)
        {
            if (!SourcePixels || SourcePixels->Num() == 0)
            {
                continue;
            }
            // Moved, not copied: the live view shares the colorized payload below.
            Payload = &Payloads.Add(OutputConfig.OutputType, FSensorPayload::MakeLdr(MoveTemp(*SourcePixels)));
        }

        FCameraFrameRecord& Image = Out.Records.Emplace_GetRef(*Payload);
        Image.Channel = OutputConfig.Subfolder;
        Image.Extension = OutputConfig.GetExtension();
        Image.Encoding = Encoding;
        Image.Format = OutputConfig.Format;
        Image.Quality = OutputConfig.Quality;
        Image.Raster = In.Raster;
        Image.Camera = Out.Timing.CameraIntrinsics;
    }

    // The live view: the colorized image, the payload an output of it already holds, else its own.
    if (In.bVisualize)
    {
        if (const FSensorPayloadRef* Colorized = Payloads.Find(ESemanticOutputType::Colorized))
        {
            Out.Visualization = *Colorized;
        }
        else if (ColorizedPixels.Num() > 0)
        {
            Out.Visualization = FSensorPayload::MakeLdr(MoveTemp(ColorizedPixels));
        }
    }
    return Out;
}

void USemanticSegmentationSensor::OnFrameDelivered(const FCameraFrameOutput& Output)
{
    // NOTE: a counter of the sensor's (Blueprint reads it), on the game thread, after the frame's emits.
    FramesExported++;

    // RS ADR-0052 decision 15: the session's account of checked two-draw frames, from the frame's own record (its
    // computing's count, InstanceMismatchPixels: -1 when the frame was not checked, which counts nothing). Read by
    // SessionStatsToJson; reset with the base's account (OnSessionStatsReset). One Warning per session, at the first
    // delivered frame with a pixel the draws disagree on.
    // Tests: RealisticSensors.Segmentation.Lookup.SessionStatsTotalTheMismatches, .MismatchWarnsOncePerSession.
    const int32 Mismatch = Output.Timing.InstanceMismatchPixels;
    if (Mismatch < 0)
    {
        return;
    }
    ++SessionCheckedFrames;
    if (Mismatch == 0)
    {
        return;
    }
    ++SessionMismatchFrames;
    SessionMismatchPixels += Mismatch;
    if (!bSaidDrawsDisagree)
    {
        bSaidDrawsDisagree = true;
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SemanticSegmentationSensor %s: frame %lld: the two instance draws disagree on %d pixels; they are written "
                 "unlabelled (class 0, no instance). Each frame's count is its metadata's instance_mismatch_pixels, the "
                 "session's is session_stats.instance_mismatch_pixels (RS ADR-0052 decision 15)"),
            *GetSensorName(), Output.Timing.FrameNumber, Mismatch);
    }
}

TSharedRef<FJsonObject> USemanticSegmentationSensor::SessionStatsToJson(bool bFinal) const
{
    TSharedRef<FJsonObject> Root = Super::SessionStatsToJson(bFinal);
    // RS ADR-0052 decision 15: written only when the session delivered a frame whose two draws were checked, so a
    // session drawn once, at rest or with a stencil material without the depth token writes what it wrote before (the
    // owner: no golden moves). A consumer's check: instance_mismatch_pixels is 0 or absent.
    if (SessionCheckedFrames > 0)
    {
        Root->SetNumberField(TEXT("instance_mismatch_pixels"), static_cast<double>(SessionMismatchPixels));
        Root->SetNumberField(TEXT("instance_mismatch_frames"), static_cast<double>(SessionMismatchFrames));
    }
    return Root;
}

void USemanticSegmentationSensor::OnSessionStatsReset()
{
    Super::OnSessionStatsReset();
    SessionCheckedFrames = 0;
    SessionMismatchFrames = 0;
    SessionMismatchPixels = 0;
    bSaidDrawsUnchecked = false;
    bSaidDrawsDisagree = false;
}

bool USemanticSegmentationSensor::StencilMaterialWritesDepthToken()
{
    // NOTE: the material DRAWN, as ApplyStencilMaterial applied it at the start, not Config.StencilMaterial: that can be
    // written later without a restart and is then not what the renders use (a sensor started with a material that
    // writes no token would be checked against the label in green and blue: nearly every labelled pixel unlabelled).
    // Asked of the material object once and kept with it (a weak pointer, so a material collected and another made at
    // its address is asked again). A runtime query (the material's cached parameter data, cooked with it), not an
    // editor one, so a packaged build gives the same answer.
    // Test: RealisticSensors.Segmentation.Lookup.MaterialAskedIsTheOneDrawn.
    const UMaterialInterface* Material = AppliedStencilMaterial;
    if (!Material)
    {
        DepthTokenAskedOf.Reset();
        bDepthTokenAnswer = false;
        return false;
    }
    if (DepthTokenAskedOf.Get() != Material)
    {
        float Scale = 0.0f;
        bDepthTokenAnswer = Material->GetScalarParameterValue(FMaterialParameterInfo(TEXT("DepthTokenScale")), Scale)
            && Scale > 0.0f;
        DepthTokenAskedOf = Material;
    }
    return bDepthTokenAnswer;
}

ESegStencilShaders USemanticSegmentationSensor::StencilMaterialShaders() const
{
    // The shader map is asked directly to tell "no compiled shaders" from "reads more": ReadsOnlyDepthAndStencil
    // answers false for both.
    const UMaterialInterface* Material = AppliedStencilMaterial;
    const FMaterialResource* Resource = Material ? Material->GetMaterialResource(GMaxRHIShaderPlatform) : nullptr;
    if (!Resource || !Resource->GetGameThreadShaderMap())
    {
        return ESegStencilShaders::NotCompiled;
    }
    return ReadsOnlyDepthAndStencil(Material) ? ESegStencilShaders::ReadsOnlyDepthAndStencil : ESegStencilShaders::ReadsMore;
}

bool USemanticSegmentationSensor::ComputeCapturedFrameForTest(int64 Frame, const FSensorTimingInfo& Timing,
    FSensorReadbackFrame&& ClassPass, FCameraFrameOutput& Out)
{
    FSegFrameInput In;
    if (!CapturedFrames.Take(Frame, In.Captured))
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("SemanticSegmentationSensor %s: frame %lld has no capture-time tables and settings (test seam)"),
            *GetSensorName(), Frame);
        return false;
    }
    In.Timing = Timing;
    In.Raster = Timing.CameraIntrinsics.IsSet()
        ? FIntPoint(Timing.CameraIntrinsics->ImageWidth, Timing.CameraIntrinsics->ImageHeight)
        : FIntPoint(ImageWidth, ImageHeight);
    In.ClassPass = MoveTemp(ClassPass);
    Out = ComputeFrame(MoveTemp(In));
    return true;
}

// ============================================================================
// The class pass's images: one walk
// ============================================================================

bool USemanticSegmentationSensor::MakeLookupImages(const FSensorReadbackFrame& ClassPass, const FSensorReadbackFrame* SecondPass,
    bool bCheckDraws, const FSegFrameTables& Tables, TArray<FColor>* OutColorized, TArray<FColor>* OutClassID,
    TArray<FColor>* OutInstance, int32& OutMismatchPixels)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_LookupImages);
    OutMismatchPixels = -1;
    FLandedHdrPixels Low;
    FLandedHdrPixels High;
    const bool bBound = Low.Bind(ClassPass) && (!SecondPass || (High.Bind(*SecondPass) && High.Num == Low.Num))
        && Tables.InstanceTables.IsValid();
    const auto Prepare = [bBound, &Low](TArray<FColor>* Image) -> FColor*
    {
        if (!Image) { return nullptr; }
        if (!bBound) { Image->Empty(); return nullptr; }
        RS::RecycledArrays::TakeInto(*Image, Low.Num);   // the recycler's: the walk below writes every pixel
        return Image->GetData();
    };
    FColor* ColorDst = Prepare(OutColorized);
    FColor* ClassDst = Prepare(OutClassID);
    FColor* InstanceDst = Prepare(OutInstance);
    if (!bBound)
    {
        return false;
    }
    const bool bTwoDraws = SecondPass != nullptr;
    const bool bChecked = bTwoDraws && bCheckDraws;
    if (!ColorDst && !ClassDst && !InstanceDst && !bChecked)
    {
        return true;   // nothing asked for: nothing to walk (a checked frame is walked for its count)
    }

    // The number's class: the class its mesh shows (its actor's under an actor tag), from the frame's own tables; a
    // number with no entry is unlabelled (class 0, no instance). High byte 255 is the class-only pair a labelled mesh
    // past the limit wears: its low byte is its class (RS ADR-0052, RS::Labels::ClassOnlyHighByte).
    // The one decode of a pixel's two bytes into its images, which both walks below call (inlined into each).
    const TArray<uint8>& ClassOfInstance = Tables.InstanceTables->ClassOfInstance;
    const uint8* ClassOfNumber = ClassOfInstance.GetData();
    const int32 NumNumbers = ClassOfInstance.Num();
    const FColor* Colors = Tables.ClassColor;
    const auto WritePixel = [ClassOfNumber, NumNumbers, Colors, ColorDst, ClassDst, InstanceDst](int32 i, uint8 LowByte,
        uint8 HighByte)
    {
        uint8 Class = 0;
        bool bInstance = false;
        if (HighByte == RS::Labels::ClassOnlyHighByte)
        {
            Class = LowByte;
        }
        else
        {
            const int32 Number = LowByte + 256 * HighByte;
            Class = Number < NumNumbers ? ClassOfNumber[Number] : 0;
            bInstance = Class != 0;
        }
        if (ColorDst) { ColorDst[i] = Colors[Class]; }
        if (ClassDst) { ClassDst[i] = FColor(Class, Class, Class, 255); }
        if (InstanceDst) { InstanceDst[i] = bInstance ? FColor(Class, HighByte, LowByte, 255) : FColor(0, 0, 0, 255); }
    };
    if (!bChecked)
    {
        // A frame drawn once, or drawn twice and not checked (RS ADR-0052 decision 15: a stencil material that writes no
        // depth token, or whose shaders cannot say): the join as it was before that decision.
        RS::ForEachPixelParallel(Low.Num, [&Low, &High, bTwoDraws, WritePixel](int32 i)
        {
            WritePixel(i, DecodeUnitChannel(Low[i].R), bTwoDraws ? DecodeUnitChannel(High[i].R) : 0);
        });
        return true;
    }

    // RS ADR-0052 decision 15: the two draws of a frame are checked against each other. Each draw's stencil material
    // wrote, in green and blue, the depth token of the labelled surface it saw (custom depth x DepthTokenScale, and its
    // remainder within 16 cm), tested as the label is (under the occlusion test while bEnableOcclusionCorrection is on,
    // untested while it is off). Where the two pictures' tokens differ the two draws saw different surfaces, so the
    // joined number would name a third mesh: such a pixel is written with NO label (class 0, class 0's colour, no
    // instance), whatever its bytes say (the class-only pair too), and counted.
    // NOTE: the tokens are compared by their BITS, with no tolerance: equal tokens are bit-equal (both pictures are
    // RGBA16f targets, GetRenderTargetFormat and InstanceRT, drawn by one shader in one frame and widened by the same
    // call). There is no floating-point compare, so nothing depends on the compiler's floating-point mode; a
    // not-a-number against a number is a mismatch; two identical not-a-number patterns agree (the shipped material
    // writes no not-a-number: its token is a scaled depth and a fraction, gated to 0).
    // NOTE: the count is a relaxed atomic touched only on a mismatch.
    // Tests: RealisticSensors.Segmentation.Lookup.DisagreeingTokensAreUnlabelledAndCounted,
    // .DisagreeingClassOnlyPairIsUnlabelled, .MismatchCountOnlyOnACheckedFrame, .CheckedFrameWithNoImageIsCounted.
    std::atomic<int32> Mismatches{0};
    const FColor UnlabelledColor = Colors[0];
    RS::ForEachPixelParallel(Low.Num, [&Low, &High, &Mismatches, WritePixel, UnlabelledColor, ColorDst, ClassDst,
        InstanceDst](int32 i)
    {
        const FLinearColor L = Low[i];
        const FLinearColor H = High[i];
        if (((BitCast<uint32>(L.G) ^ BitCast<uint32>(H.G)) | (BitCast<uint32>(L.B) ^ BitCast<uint32>(H.B))) != 0)
        {
            Mismatches.fetch_add(1, std::memory_order_relaxed);
            if (ColorDst) { ColorDst[i] = UnlabelledColor; }
            if (ClassDst) { ClassDst[i] = FColor(0, 0, 0, 255); }
            if (InstanceDst) { InstanceDst[i] = FColor(0, 0, 0, 255); }
            return;
        }
        WritePixel(i, DecodeUnitChannel(L.R), DecodeUnitChannel(H.R));
    });
    OutMismatchPixels = Mismatches.load(std::memory_order_relaxed);
    return true;
}

bool USemanticSegmentationSensor::MakeClassPassImages(const FSensorReadbackFrame& ClassPass, const FSegFrameTables& Tables,
    TArray<FColor>* OutColorized, TArray<FColor>* OutClassID)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_ClassPassImages);
    FLandedHdrPixels Src;
    if (!Src.Bind(ClassPass))
    {
        for (TArray<FColor>* Image : { OutColorized, OutClassID })
        {
            if (Image) { Image->Empty(); }
        }
        return false;
    }

    // Each image's pixel of each stencil value, from this frame's capture-time tables, then one lookup per image per
    // pixel. A table is built only for an image asked for.
    FColor ColorOfStencil[256];
    FColor ClassPixelOfStencil[256];
    const auto Prepare = [&Src](TArray<FColor>* Image) -> FColor*
    {
        if (!Image) { return nullptr; }
        RS::RecycledArrays::TakeInto(*Image, Src.Num);   // the recycler's: the walk below writes every pixel
        return Image->GetData();
    };
    FColor* ColorDst = Prepare(OutColorized);
    FColor* ClassDst = Prepare(OutClassID);
    if (ColorDst) { BuildColorizedTable(Tables, ColorOfStencil); }
    if (ClassDst) { BuildClassIDTable(Tables, ClassPixelOfStencil); }
    if (!ColorDst && !ClassDst)
    {
        return true;   // nothing asked for: nothing to walk
    }

    RS::ForEachPixelParallel(Src.Num, [&Src, &ColorOfStencil, &ClassPixelOfStencil, ColorDst, ClassDst](int32 i)
    {
        const uint8 Stencil = DecodeUnitChannel(Src[i].R);
        if (ColorDst) { ColorDst[i] = ColorOfStencil[Stencil]; }
        if (ClassDst) { ClassDst[i] = ClassPixelOfStencil[Stencil]; }
    });
    return true;
}

void USemanticSegmentationSensor::BuildFrameTables(FSegFrameTables& Out) const
{
    // A copy of the world's tables (RS ADR-0051), which say what every number on a mesh stands for: the frame decodes
    // with what each value stood for when it was drawn. Outside a game world (no recorder) every value is itself.
    const UWorld* World = GetWorld();
    if (const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr)
    {
        const FRsLabelTables& Tables = Subsystem->GetLabelTables();
        FMemory::Memcpy(Out.ClassOfStencil, Tables.ClassOfStencil, sizeof(Out.ClassOfStencil));
    }
    else
    {
        for (int32 Stencil = 0; Stencil < 256; ++Stencil)
        {
            Out.ClassOfStencil[Stencil] = static_cast<uint8>(Stencil);
        }
    }
    FMemory::Memcpy(Out.ClassColor, ClassColorLUT, sizeof(Out.ClassColor));
}

void USemanticSegmentationSensor::ReleaseFrameSettings(int64 Frame)
{
    FSegCapturedFrame Released;
    CapturedFrames.Take(Frame, Released);
    Super::ReleaseFrameSettings(Frame);
}

void USemanticSegmentationSensor::RecordFrameSettings(int64 Frame)
{
    Super::RecordFrameSettings(Frame);
    CaptureFrame(Frame);
}

void USemanticSegmentationSensor::CaptureFrame(int64 Frame)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Seg_RecordFrameSettings);
    // A capture of a frame number already held replaces its entry. NOTE: both drivers raise the frame number on
    // every capture and reset the readback queues when it is set back (SetFrameCounter, a path change), so the
    // export that follows is this capture's. A Manual caller that repeats a number while the earlier capture of it
    // is still queued gets the earlier pixels decoded with these tables and settings.
    // The world numbered again at another owner's quiet start while this sensor's records were closed (RS ADR-0052
    // decision 12): its folder's map names the old numbers and this capture draws the new ones. The map is written
    // again before the frame, so it matches what is drawn from here; the frames already in the folder were drawn
    // with the old numbers, which one Warning says.
    // Test: RealisticSensors.Labels.Numbers.ReaderOutsideAQuietStartWritesItsMapAtItsNextCapture.
    if (bMapOwedAfterRenumbering && bInstancesAtStart)
    {
        bMapOwedAfterRenumbering = false;
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("SemanticSegmentationSensor %s: the world numbered its instances again at another session's start "
                 "since this sensor's last session; this capture writes instance_map.json again with the new numbers in "
                 "%s, which already holds frames drawn with the old ones: start a new folder to keep them apart"),
            *GetSensorName(), *GetExportBasePath());
        ExportInstanceMap();
    }
    FSegCapturedFrame& Entry = CapturedFrames.Capture(Frame);
    BuildFrameTables(Entry.Tables);   // built in place: the tables are 1,280 bytes and a pointer
    Entry.Settings.Outputs = Outputs;
    Entry.Settings.bEnableInstanceOutput = Config.bEnableInstanceOutput;
    if (bIsInitialized)
    {
        bRecordedEnableInstanceOutput = Config.bEnableInstanceOutput;   // what sensor_config.json and teardown read
    }
    // The frame's draws and the instance tables it decodes with (RS ADR-0052), taken together, before the draws. 0 (at
    // rest, no loan) whenever this sensor is not one of the world's instance readers, whatever its live switch says
    // (the design's C3: a sensor started with instances off and switched on never asked for the numbers, and would
    // read class numbers as instance numbers), and with the live switch off.
    // Test: RealisticSensors.Segmentation.Lookup.NotAnInstanceReaderDecodesAtRest.
    Entry.Settings.InstanceDraws = 0;
    Entry.Tables.InstanceTables.Reset();
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* Subsystem = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (Config.bEnableInstanceOutput && Subsystem && Subsystem->IsInstanceReader(this))
    {
        Entry.Tables.InstanceTables = Subsystem->GetInstanceTables();
        Entry.Settings.InstanceDraws = Entry.Tables.InstanceTables->Draws;
        if (Entry.Settings.InstanceDraws == 2 && !(InstanceRT && InstanceAsyncReadback && InstanceAsyncReadback->IsInitialized()))
        {
            // Two draws need the second target and its queue; without them the frame could never be read (half of each
            // number). It is drawn at rest instead: its class picture right, no instance picture (RS ADR-0052).
            if (!bSaidNoSecondTarget)
            {
                bSaidNoSecondTarget = true;
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("SemanticSegmentationSensor %s: its world draws instances twice and this sensor has no second "
                         "render target or readback queue (it could not be made at its start): its frames are drawn at "
                         "rest, with their class pictures and no instance picture, until it is started again"),
                    *GetSensorName());
            }
            Entry.Settings.InstanceDraws = 0;
            Entry.Tables.InstanceTables.Reset();
        }
    }
    // RS ADR-0052 decision 15: a frame drawn twice is checked at its join when the stencil material DRAWN writes the
    // depth token: it carries the marker (a scalar parameter DepthTokenScale above 0) AND its compiled shaders read only
    // depth and stencil (the predicate CapturePasses asks for the lighting-off state). The shipped material's debug view
    // (bEnableSceneView: the lit scene where nothing labelled is seen, no token anywhere) keeps the marker and reads the
    // scene's colour: there a token compare would unlabel nearly every labelled pixel. A frame that fails is joined
    // unchecked, as before, and the first such frame of a session (and outside one: the account resets at the start too,
    // OnSessionStatsReset) says the one reason in a Warning. Each frame drawn twice asks again: the drawn material changes
    // only at a start, but its shaders can be compiled later, and from then its frames are checked.
    // NOTE: a started sensor's own material is not expected to lack its shaders at a real capture: the start compiles
    // them synchronously in an editor (UCameraSensorBase::AddPostProcessingMaterial, EnsureIsComplete) and a cooked build
    // loads them with it. Under -nullrhi no material has any.
    // Tests: RealisticSensors.Segmentation.Lookup.MaterialWithoutTheTokenJoinsUnchecked,
    // .MaterialReadingTheSceneJoinsUnchecked, .MaterialAskedIsTheOneDrawn.
    Entry.Settings.bDrawsChecked = false;
    if (Entry.Settings.InstanceDraws == 2)
    {
        const TCHAR* Reason = nullptr;
        if (!AppliedStencilMaterial)
        {
            Reason = TEXT("no stencil material was applied at its start; so are its later frames until it is started "
                          "again with one");
        }
        else if (!StencilMaterialWritesDepthToken())
        {
            Reason = TEXT("its stencil material has no scalar parameter DepthTokenScale above 0, so it writes no depth "
                          "token; so are its later frames until it is started again with another material");
        }
        else
        {
            switch (StencilMaterialShaders())
            {
                case ESegStencilShaders::NotCompiled:
                    Reason = TEXT("its stencil material has no compiled shaders on this platform yet, so what it writes "
                                  "cannot be told; its later frames are checked once they are there");
                    break;
                case ESegStencilShaders::ReadsMore:
                    Reason = TEXT("its stencil material also reads the scene's colour (its debug view, bEnableSceneView), "
                                  "where it writes no depth token; so are its later frames until it is started again "
                                  "with another material");
                    break;
                case ESegStencilShaders::ReadsOnlyDepthAndStencil:
                    break;
            }
        }
        Entry.Settings.bDrawsChecked = Reason == nullptr;
        if (Reason && !bSaidDrawsUnchecked)
        {
            bSaidDrawsUnchecked = true;
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("SemanticSegmentationSensor %s: frame %lld, drawn twice, is joined unchecked (RS ADR-0052 decision "
                     "15) because %s (material %s)"),
                *GetSensorName(), Frame, Reason,
                AppliedStencilMaterial ? *AppliedStencilMaterial->GetPathName() : TEXT("none"));
        }
    }
}

// ============================================================================
// Colorization
// ============================================================================

void USemanticSegmentationSensor::BuildColorizedTable(const FSegFrameTables& Tables, FColor (&Out)[256])
{
    // Colorize from the RESOLVED class, not the raw stencil. A remapped stencil has no
    // palette color of its own, and patching per-value LUT entries to fake one is how
    // an alias silently repainted a whole class. One lookup, one source of truth: the
    // per-stencil colour below is built from this frame's resolved class, not kept. Class and colour
    // are both the frame's capture-time tables.
    for (int32 Stencil = 0; Stencil < 256; ++Stencil)
    {
        Out[Stencil] = Tables.ClassColor[Tables.ClassOfStencil[Stencil]];
    }
}

void USemanticSegmentationSensor::BuildClassIDTable(const FSegFrameTables& Tables, FColor (&Out)[256])
{
    for (int32 Stencil = 0; Stencil < 256; ++Stencil)
    {
        const uint8 ClassID = Tables.ClassOfStencil[Stencil];
        Out[Stencil] = FColor(ClassID, ClassID, ClassID, 255);
    }
}

// ============================================================================
// Metadata
// ============================================================================

void USemanticSegmentationSensor::PopulateConfigMetadata(FSensorMetadataBuilder& Builder) const
{
    Super::PopulateConfigMetadata(Builder);

    TSharedPtr<FJsonObject> SemanticConfig = MakeShared<FJsonObject>();

    // Palette info: the world's data asset (RS ADR-0051 decision 2), under the key the files always had
    if (const USemanticPaletteAsset* Palette = WorldLabelPalette())
    {
        SemanticConfig->SetStringField(TEXT("palette"), Palette->PaletteName);

        // Full class list (ML consumers need this to decode ClassID images)
        TArray<TSharedPtr<FJsonValue>> ClassArray;
        for (const FSemanticClassEntry& Entry : Palette->Classes)
        {
            TSharedPtr<FJsonObject> EntryObj = MakeShared<FJsonObject>();
            EntryObj->SetNumberField(TEXT("class_id"), Entry.ClassID);
            EntryObj->SetStringField(TEXT("class_name"), Entry.ClassName);

            TArray<TSharedPtr<FJsonValue>> ColorArray;
            ColorArray.Add(MakeShared<FJsonValueNumber>(Entry.Color.R));
            ColorArray.Add(MakeShared<FJsonValueNumber>(Entry.Color.G));
            ColorArray.Add(MakeShared<FJsonValueNumber>(Entry.Color.B));
            EntryObj->SetArrayField(TEXT("color_rgb"), ColorArray);

            ClassArray.Add(MakeShared<FJsonValueObject>(EntryObj));
        }
        SemanticConfig->SetArrayField(TEXT("class_list"), ClassArray);
    }

    // Outputs
    TArray<TSharedPtr<FJsonValue>> OutputsArray;
    for (const FSemanticOutputConfig& OutputConfig : Outputs)
    {
        TSharedPtr<FJsonObject> OutputObj = MakeShared<FJsonObject>();
        OutputObj->SetBoolField(TEXT("enabled"), OutputConfig.bEnabled);
        OutputObj->SetStringField(TEXT("subfolder"), OutputConfig.Subfolder);
        OutputObj->SetStringField(TEXT("output_type"), UEnum::GetValueAsString(OutputConfig.OutputType));
        OutputObj->SetStringField(TEXT("format"), UEnum::GetValueAsString(OutputConfig.Format));
        if (OutputConfig.Format == EImageExportFormat::JPG)
        {
            OutputObj->SetNumberField(TEXT("quality"), OutputConfig.Quality);
        }
        OutputsArray.Add(MakeShared<FJsonValueObject>(OutputObj));
    }
    SemanticConfig->SetArrayField(TEXT("outputs"), OutputsArray);

    if (Config.StencilMaterial)
    {
        SemanticConfig->SetStringField(TEXT("stencil_material"), Config.StencilMaterial->GetPathName());
    }

    SemanticConfig->SetBoolField(TEXT("realtime_rt_enabled"), bEnableVisualizationRT);
    // The world's prefix, as stored (RS ADR-0051). auto_label_on_init is gone with bAutoLabelOnInit (RS ADR-0052): the
    // world labels while a reader lives, so a started sensor always has its labels.
    SemanticConfig->SetStringField(TEXT("auto_label_tag_prefix"), USensorWorldSubsystem::ResolveLabelTagPrefix(this));

    // Instance segmentation config. What the files say is what the sensor does (RS ADR-0052): instance output is on
    // only for a sensor that reads instances (decided at its start) whose switch, as last recorded, is on; the map's
    // keys are written for every sensor that reads instances, whose map exists whatever its switch says.
    // Tests: RealisticSensors.Segmentation.Instances.*.
    SemanticConfig->SetBoolField(TEXT("instance_output_enabled"), bInstancesAtStart && RecordedEnableInstanceOutput());
    if (bInstancesAtStart)
    {
        SemanticConfig->SetNumberField(TEXT("instance_count"), InstanceMap.Num());
        SemanticConfig->SetNumberField(TEXT("actor_count"), ActorMap.Num());
        SemanticConfig->SetBoolField(TEXT("auto_track_instances"), Config.bAutoTrackInstances);
        SemanticConfig->SetStringField(TEXT("instance_method"), TEXT("stencil_draws"));   // RS ADR-0052
        SemanticConfig->SetNumberField(TEXT("schema_version"), 2);
        SemanticConfig->SetStringField(TEXT("instance_unit"), TEXT("component"));
    }

    Builder.AddCustomObject(TEXT("semantic_config"), SemanticConfig);

    // The tolerance below which a tracked component's per-frame pose is treated as
    // unchanged and omitted from TrackedActors. Exported because it is a lossy floor a
    // consumer inherits without being able to see it in the data: motion smaller than
    // this was discarded, and a consumer must never have to guess how much.
    if (bInstancesAtStart && Config.bAutoTrackInstances)
    {
        if (const UWorld* World = GetWorld())
        {
            if (const USensorWorldSubsystem* Subsystem = World->GetSubsystem<USensorWorldSubsystem>())
            {
                TSharedPtr<FJsonObject> Epsilon = MakeShared<FJsonObject>();
                Epsilon->SetNumberField(TEXT("location_cm"), Subsystem->ComponentPoseEpsilonCm);
                Epsilon->SetNumberField(TEXT("rotation_deg"), Subsystem->ComponentPoseEpsilonDeg);
                Epsilon->SetNumberField(TEXT("scale"), Subsystem->ComponentPoseEpsilonScale);
                Builder.AddCustomObject(TEXT("component_pose_epsilon"), Epsilon);
            }
        }
    }

    TArray<FString> Subfolders = SensorOutputHelpers::GetOutputSubfolders(
        Outputs,
        CommonSettings.bExportFrameMetadata ? CommonSettings.MetadataSubfolder : FString());
    Builder.AddCustomArray(TEXT("output_subfolders"), Subfolders);
}

void USemanticSegmentationSensor::PopulateFrameMetadata(const FSensorTimingInfo& TimingInfo, FSensorMetadataBuilder& Builder) const
{
    Super::PopulateFrameMetadata(TimingInfo, Builder);
    // RS ADR-0036: which landscape grass this frame drew (the class raster's ground cover depends on it).
    // FIXME: the FINAL frame of a session rendered through render_api carries counts sampled after its
    // capture. Seen 2026-11-16 in a consumer's 451-frame render, on RS 090c4430 and 084b0182 alike:
    // frames 0-448 write 1266 components / 4170948 instances, frame 449 writes 53 / 52427 (55 / 52641
    // on the later commit), the same in every run, while its pictures match the frames before. The
    // counts ride TimingInfo.LandscapeGrass, taken once per capture tick in SensorWorldRecording.cpp
    // (PrepareCapture); which timing record the last frame is given at the session's end is not
    // looked into. Not checked: the thermal sensor's same field, and a session driven by rs_client.
    FRSLandscapeGrassControl::AddFrameMetadata(TimingInfo.LandscapeGrass, Builder);
    // RS ADR-0052: a frame drawn with instances says how many stencil draws it took (1, or 2 in a world whose numbers
    // need the high byte), from the frame's own capture-time settings (its computing put it on its timing record).
    // Test: RealisticSensors.Segmentation.Lookup.FrameMetadataStatesTheDraws.
    if (TimingInfo.InstanceDraws > 0)
    {
        Builder.AddCustomField(TEXT("instance_draws"), static_cast<int64>(TimingInfo.InstanceDraws));
    }
    // RS ADR-0052 decision 15: a frame drawn twice and checked says how many of its pixels the two draws disagree on (0
    // included), written unlabelled; no key for a frame that was not checked (the owner: no golden moves).
    // Tests: RealisticSensors.Segmentation.Lookup.MismatchCountOnlyOnACheckedFrame,
    // .DisagreeingTokensAreUnlabelledAndCounted.
    if (TimingInfo.InstanceMismatchPixels >= 0)
    {
        Builder.AddCustomField(TEXT("instance_mismatch_pixels"), static_cast<int64>(TimingInfo.InstanceMismatchPixels));
    }
}
