#include "Core/SensorFramePipeline.h"
#include "Core/LogCategories.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterface.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

FSensorFrameSettings FSensorFrameSettings::FromSensor(ISensorInterface& Sensor)
{
    const FSensorCommonSettings& Common = Sensor.GetCommonSettings();
    FSensorFrameSettings Settings;
    Settings.Identity = FSensorOutput::ResolveIdentity(Sensor);
    Settings.Target = FSensorOutput::ResolveEmitTarget(Sensor);
    Settings.bExportFrameMetadata = Common.bExportFrameMetadata;
    Settings.MetadataSubfolder = Common.MetadataSubfolder;
    return Settings;
}

FSensorFramePipeline::FSensorFramePipeline(ISensorFrameSource& InSource)
    : Source(InSource)
{
}

FSensorFramePipeline::~FSensorFramePipeline() = default;

// ============================================================================
// One capture
// ============================================================================

TArray<FReadbackQueueSlot> FSensorFramePipeline::TakeReadbackSlots()
{
    TArray<FReadbackQueueSlot> Slots;
    Source.GatherReadbackSlots(Slots);
    Slots.RemoveAll([](const FReadbackQueueSlot& Slot) { return Slot.Queue == nullptr; });
    CurrentSlotNames.Reset();
    for (const FReadbackQueueSlot& Slot : Slots) { CurrentSlotNames.Add(Slot.Name); }
    return Slots;
}

void FSensorFramePipeline::MakeRoomForCapture(const FSensorTimingInfo& TimingInfo)
{
    Rendezvous.BeginTick();
    const TArray<FReadbackQueueSlot> Slots = TakeReadbackSlots();
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_MakeRoomForEnqueue);
    Rendezvous.MakeRoomForEnqueue(Slots,
        [this, &TimingInfo](int64 Frame, TArrayView<const FReadbackRendezvous::ECompanion> PerSlot)
        {
            return ExportDecidedFrame(Frame, PerSlot, TimingInfo);
        });
}

void FSensorFramePipeline::RecordFrame(int64 Frame)
{
    CapturedFrameSettings.Capture(Frame) = Source.MakeFrameSettings();
    Source.RecordFrameSettings(Frame);
}

void FSensorFramePipeline::NoteEnqueueRefused(const IReadbackRendezvousQueue& Queue, int64 Frame)
{
    TArray<FReadbackQueueSlot> Slots;
    Source.GatherReadbackSlots(Slots);
    if (const FReadbackQueueSlot* Slot = Slots.FindByPredicate([&Queue](const FReadbackQueueSlot& S) { return S.Queue == &Queue; }))
    {
        Rendezvous.NoteEnqueueRefused(Frame, Slot->Name, Slot->bRequired);
    }
    // NOTE: a queue that is not one of the slots is not in the rendezvous's frame set: nothing of
    // its frame is counted there, so there is nothing to account for.
}

int32 FSensorFramePipeline::ExportReady(const FSensorTimingInfo& TimingInfo)
{
    // bSynchronous: the caller flushed every queue, so nothing pending will still arrive.
    const TArray<FReadbackQueueSlot> Slots = TakeReadbackSlots();
    return Rendezvous.ExportReady(Slots, TimingInfo.bSynchronous,
        [this, &TimingInfo](int64 Frame, TArrayView<const FReadbackRendezvous::ECompanion> PerSlot)
        {
            return ExportDecidedFrame(Frame, PerSlot, TimingInfo);
        });
}

void FSensorFramePipeline::DrainReadbacks(const FSensorTimingInfo& LastTimingInfo)
{
    // NOTE: empty the export queue before EVERY drained frame. The tail arrives all at once,
    // and one drained frame of a thermal sensor alone queues ~16 files. With the queue empty
    // before each frame, a frame's own exports always fit. Blocking is acceptable here: the
    // session is over.
    // (This flush is no longer what keeps the files: the game thread now WAITS for a slot in
    // a full queue instead of skipping the export, and a skip is counted — RS ADR-0041. The
    // flush keeps that wait out of the middle of a frame.)
    FSensorTimingInfo DrainTimingInfo = LastTimingInfo;
    DrainTimingInfo.bSynchronous = true;   // every queue was flushed before this
    const TArray<FReadbackQueueSlot> Slots = TakeReadbackSlots();
    Rendezvous.DrainAtSessionEnd(Slots,
        [this, &DrainTimingInfo](int64 Frame, TArrayView<const FReadbackRendezvous::ECompanion> PerSlot)
        {
            FSensorExportUtils::FlushPendingExports(5.0f);
            return ExportDecidedFrame(Frame, PerSlot, DrainTimingInfo);
        });
}

FReadbackRendezvous::EExportResult FSensorFramePipeline::ExportDecidedFrame(int64 Frame,
    TArrayView<const FReadbackRendezvous::ECompanion> PerSlot, const FSensorTimingInfo& TimingInfo)
{
    using EExportResult = FReadbackRendezvous::EExportResult;
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_ExportReadbackFrame);
    FReadbackFrame F;
    F.Frame = Frame;
    F.TimingInfo = TimingInfo;
    // NOTE: CurrentSlotNames is the rendezvous's slot list of THIS tick (TakeReadbackSlots), read on the
    // game thread with the queues it names.
    F.SlotNames.Append(CurrentSlotNames);
    F.PerSlot.Append(PerSlot.GetData(), PerSlot.Num());

    // The session's backlog policy "drop" (testbed perf 3d decision 4, RS ADR-0049 decision 6;
    // ESensorBacklogPolicy): a worker with no room would make this gather WAIT (SubmitFrameCompute). Instead the
    // WHOLE frame is dropped here, before anything of it is polled or computed: its landed readbacks, the required
    // ones (segmentation's second draw among them) and every companion (thermal's material-id pass), are discarded by the rendezvous right after this
    // returns, as it discards a frame it drops whole (RS ADR-0035), and the frame is counted as dropped by the
    // policy, never as exported, refused or lost. Its number is not reused, and its capture-time copies are
    // released now (ReleaseFrame), so drops never push another frame's copy out of a store. "Full" is
    // judged after the frames that have FINISHED are delivered (MakeFrameWorkerRoom): a drop only where "wait"
    // would have blocked. A synchronous capture, the session-end drain (bSynchronous) and a capture outside a
    // session (Wait) never drop. The DVS, whose frames are not the rendezvous's, decides at its capture instead
    // (UDVSSensor::DropsFrameByPolicy), with the same room test and release. Tests:
    // RealisticSensors.BacklogPolicy.Drop.*.
    if (SessionBacklogPolicy == ESensorBacklogPolicy::Drop && !TimingInfo.bSynchronous && !MakeFrameWorkerRoom(1))
    {
        ReleaseFrame(Frame);
        UE_LOG(LogRealisticSensors, Verbose,
            TEXT("%s %s: frame %lld dropped whole by the session's backlog policy \"drop\" (its frame "
                 "worker holds %d frame(s), its cap)"), Source.GetFrameSourceClass(), *Source.GetFrameSourceName(), Frame,
            FrameWorker->NumInFlight());
        return EExportResult::DroppedByPolicy;
    }
    // NOTE: the frame is counted as exported here, at its gather, as it was when it was written in this tick:
    // every gathered frame is delivered before the session's stats are final (the session end flushes the frame
    // worker), so the session's numbers are the in-tick export's.
    // A refused frame (no capture-time settings, or the sensor's own copy missing) is lost, not exported: the
    // rendezvous counts it so (frames_unaccounted, the LOST DATA line). It once counted as exported and complete.
    // Test: RealisticSensors.CameraSensor.RefusedFrameIsLost.*.
    return GatherAndSubmitFrame(F) ? EExportResult::Exported : EExportResult::Refused;
}

// ============================================================================
// Capture-time settings
// ============================================================================

bool FSensorFramePipeline::TakeFrameSettings(int64 Frame, FSensorFrameSettings& Out, bool bKeepSettings)
{
    // The frame's capture-time settings, for the length of its export (GetFrameSettings). A frame with none is
    // not exported: built from the sensor now, its records could go to another sink list, folder or outputs
    // than it was captured under, without a word — and once the per-pixel work runs on a worker, that read of
    // the live sensor is a data race. Tests: RealisticSensors.CameraSensor.CaptureTimeSettings.NoCopyRefused,
    // RealisticSensors.DVS.CaptureTimeSettings.NoCopyRefused, RealisticSensors.FramePipeline.NoCopyIsLost.
    // NOTE: production can reach it. The store keeps the latest 2 x MaxPendingRequests captures (every
    // capture records, even one whose enqueue was refused), so a frame still queued after that many later
    // captures has lost its entry. A Manual caller that repeats a frame number while the earlier capture of
    // it is queued replaces the entry instead: that frame exports with the later capture's settings.
    bool bHeld = false;
    if (bKeepSettings)
    {
        const FSensorFrameSettings* Kept = CapturedFrameSettings.Find(Frame);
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
            TEXT("%s %s: frame %lld has no capture-time settings; not exported "
                 "(exported with the settings now, it could go to another frame's sinks, folder or outputs)"),
            Source.GetFrameSourceClass(), *Source.GetFrameSourceName(), Frame);
    }
    return bHeld;
}

void FSensorFramePipeline::ReleaseFrame(int64 Frame)
{
    Source.ReleaseFrameSettings(Frame);
    FSensorFrameSettings Released;
    CapturedFrameSettings.Take(Frame, Released);
}

void FSensorFramePipeline::ExportWithFrameSettings(FSensorFrameSettings& Settings, TFunctionRef<void()> Export)
{
    TOptional<FSensorFrameSettings> Outer = MoveTemp(ExportFrameSettings);
    ExportFrameSettings.Emplace(MoveTemp(Settings));
    Export();
    Settings = MoveTemp(ExportFrameSettings.GetValue());
    ExportFrameSettings = MoveTemp(Outer);
}

const FSensorFrameSettings* FSensorFramePipeline::GetFrameSettings() const
{
    if (ExportFrameSettings)
    {
        return &*ExportFrameSettings;
    }
    UE_LOG(LogRealisticSensors, Error,
        TEXT("%s %s: a frame emit outside a frame export has no capture-time settings; not emitted"),
        Source.GetFrameSourceClass(), *Source.GetFrameSourceName());
    return nullptr;
}

// ============================================================================
// The frame worker (perf 3d, RS ADR-0049): gather on the game thread, compute off it, deliver on it a capture later
// ============================================================================

bool FSensorFramePipeline::GatherAndSubmitFrame(const FReadbackFrame& Frame)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_GatherFrame);
    // NOTE: the collect step of the one pipeline every sensor on the frame worker shares (RS ADR-0049 decision 1): on
    // the game thread, the frame's capture-time settings taken (a frame with none is refused: decision 3), the
    // sensor's own gather (its raw polls and copies), then the computing handed over. A new sensor writes GatherFrame
    // and its computing, never its own threading.
    FSensorFrameSettings Settings;
    if (!TakeFrameSettings(Frame.Frame, Settings, /*bKeepSettings*/ false))
    {
        return false;
    }

    // The gather reads the frame's settings as its in-tick export did (a camera sensor: IsFrameHDR, GetFrameRaster);
    // the settings then travel with the frame, so its delivery emits with them and never with the sensor's now.
    FSensorFrameCompute Compute;
    bool bGathered = false;
    ExportWithFrameSettings(Settings, [this, &Frame, &Compute, &bGathered]() { bGathered = Source.GatherFrame(Frame, Compute); });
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

void FSensorFramePipeline::EnsureFrameWorker()
{
    // One worker for the life of the sensor, its cap the readback queues' depth
    // (FSensorAsyncReadback::MaxPendingRequests, 8 computings): a
    // sensor whose frames come through the rendezvous hands over one computing per frame, so the worker holds no more
    // frames than its readback queues did. The DVS hands over two per frame (its source RGB, then its batch), so for it
    // the cap is four frames' steps. NOTE: chosen, not measured: a cap that bounds memory as the queues did.
    if (!FrameWorker)
    {
        FrameWorker = MakeUnique<TSensorFrameWorker<FSensorFrameOutput>>(FSensorAsyncReadback::MaxPendingRequests);
    }
}

bool FSensorFramePipeline::SubmitFrameCompute(int64 Frame, FSensorFrameSettings&& Settings, FSensorFrameCompute&& Compute)
{
    EnsureFrameWorker();   // a sensor driven before its first init: the tests

    // At the cap: wait. The oldest frame is delivered, the capture slows, nothing is lost; counted (GetFrameWorkerWaitStats,
    // session_stats frame_worker_waits / frame_worker_wait_ms). It waits under either backlog policy: a computing that
    // reaches here belongs to a frame already taken, and "drop" drops a frame whole BEFORE it is taken (the
    // rendezvous's gather, ExportDecidedFrame; the DVS at its capture), never a part of one.
    // Test: RealisticSensors.CameraSensor.RgbOnWorker.CapWaitLosesNothing.
    if (!FrameWorker->HasRoom())
    {
        FScopedExportAccount ExportScope(Rendezvous.GetExportAccount());
        FrameWorker->WaitForOldest([this](int64, FSensorFrameOutput&& Output) { DeliverFrame(MoveTemp(Output)); });
    }
    return FrameWorker->Submit(Frame,
        [Compute = MoveTemp(Compute), Settings = MoveTemp(Settings)]() mutable
        {
            FSensorFrameOutput Output = Compute();
            Output.Settings = MoveTemp(Settings);
            return Output;
        });
}

bool FSensorFramePipeline::MakeFrameWorkerRoom(int32 Computings)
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

void FSensorFramePipeline::CollectFinishedFrames()
{
    if (!FrameWorker || FrameWorker->NumInFlight() == 0)
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_CollectFrames);
    FScopedExportAccount ExportScope(Rendezvous.GetExportAccount());   // the frames' files are this sensor's
    FrameWorker->Collect([this](int64, FSensorFrameOutput&& Output) { DeliverFrame(MoveTemp(Output)); });
}

void FSensorFramePipeline::FlushFrameWorker(bool bRoomPerFrame)
{
    if (!FrameWorker || FrameWorker->NumInFlight() == 0)
    {
        return;
    }
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_FlushFrameWorker);
    FScopedExportAccount ExportScope(Rendezvous.GetExportAccount());   // the frames' files are this sensor's
    FrameWorker->Flush([this, bRoomPerFrame](int64, FSensorFrameOutput&& Output)
    {
        if (bRoomPerFrame)
        {
            FSensorExportUtils::FlushPendingExports(5.0f);   // room for this frame (the drain's NOTE)
        }
        DeliverFrame(MoveTemp(Output));
    });
}

// ============================================================================
// Delivery
// ============================================================================

void FSensorFramePipeline::DeliverFrame(FSensorFrameOutput&& Output)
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
        for (const FSensorFrameRecord& Record : Output.Records)
        {
            FString File = EmitFrameRecord(Output.Timing, Record);
            if (!File.IsEmpty())
            {
                OutputFiles.Add(MoveTemp(File));
            }
        }
        if (Output.Visualization.IsValid())
        {
            Source.ShowLiveView(Output.Visualization.ToSharedRef());
        }
        Source.DeliverFrameMetadata(Output, MoveTemp(OutputFiles));
        Source.OnFrameDelivered(Output);
    });
}

FString FSensorFramePipeline::EmitFrameRecord(const FSensorTimingInfo& TimingInfo, const FSensorFrameRecord& Record)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_EmitImage);
    const FSensorFrameSettings* Settings = GetFrameSettings();
    if (!Settings)
    {
        return FString();
    }
    if (Record.DataEncoding != ESensorDataEncoding::None)
    {
        // A data file (the DVS's event files, the LiDAR's point files): the call their in-tick export made, with the
        // capture-time identity.
        return FSensorOutput::EmitFrameData(Settings->Identity, Settings->Target, TimingInfo, Record.Channel,
            Record.Extension, Record.Payload, Record.DataEncoding, Record.bAllowEmpty);
    }
    // An image, with the fields the frame's computing filled (the capture-time raster and camera, the capture-time
    // outputs).
    return FSensorOutput::EmitFrameImage(Settings->Identity, Settings->Target, TimingInfo, Record.Channel, Record.Extension,
        Record.Payload, Record.Raster.X, Record.Raster.Y, Record.Encoding, Record.Camera, Record.Format, Record.Quality);
}

void FSensorFramePipeline::EmitFrameMetadata(const FSensorTimingInfo& TimingInfo, const TArray<FString>& OutputFiles,
    TFunctionRef<void(FSensorMetadataBuilder&)> Populate)
{
    // The switch the frame was captured with (GetFrameSettings).
    const FSensorFrameSettings* FrameSettings = GetFrameSettings();
    if (!FrameSettings || !FrameSettings->bExportFrameMetadata)
    {
        return;
    }
    const FSensorFrameSettings& Settings = *FrameSettings;
    TRACE_CPUPROFILER_EVENT_SCOPE(RS_Camera_FrameMetadata);

    FSensorMetadataBuilder Builder;
    Populate(Builder);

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

bool FSensorFramePipeline::DeliverCapturedFrameForTest(int64 Frame, FSensorFrameOutput&& Output)
{
    if (!TakeFrameSettings(Frame, Output.Settings, /*bKeepSettings*/ false))
    {
        return false;
    }
    DeliverFrame(MoveTemp(Output));
    return true;
}

// ============================================================================
// Session
// ============================================================================

void FSensorFramePipeline::ResetSession()
{
    EnsureFrameWorker();
    const TArray<FReadbackQueueSlot> Slots = TakeReadbackSlots();
    Rendezvous.ResetSession(Slots);
    FrameWorker->ResetWaitStats();
}

void FSensorFramePipeline::OnQueuesReset()
{
    Rendezvous.OnQueuesReset();
    CapturedFrameSettings.Empty();
}

void FSensorFramePipeline::LogSessionEnd() const
{
    // The session's readback account: one line.
    if (Rendezvous.LostAnything())
    {
        UE_LOG(LogRealisticSensors, Warning, TEXT("ReadbackRendezvous: '%s' LOST DATA this session: %s"),
            *Source.GetFrameSourceName(), *Rendezvous.SummaryLine());
    }
    else
    {
        UE_LOG(LogRealisticSensors, Log, TEXT("ReadbackRendezvous: '%s' session: %s"),
            *Source.GetFrameSourceName(), *Rendezvous.SummaryLine());
    }
    // Frames the session's backlog policy dropped: asked for, so a Warning, not the LOST DATA line (LostAnything does
    // not count them), once per sensor per session.
    if (const int64 DroppedByPolicy = GetFramesDroppedByPolicy(); DroppedByPolicy > 0)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("%s: '%s' dropped %lld whole frame(s) this session under its backlog policy \"drop\" "
                 "(capture kept its rate; session_stats frames_dropped_by_policy)"),
            Source.GetFrameSourceClass(), *Source.GetFrameSourceName(), DroppedByPolicy);
    }
}

TSharedRef<FJsonObject> FSensorFramePipeline::SessionStatsToJson(bool bFinal) const
{
    TSharedRef<FJsonObject> Root = Rendezvous.StatsToJson(bFinal);
    // The frame worker's account (testbed perf 3d step 7), written always, 0 when
    // nothing happened: the cap waits (WaitForOldest calls that blocked) and their wall time, and the frames the
    // session's Drop policy dropped whole. NOTE: the waits are timing-dependent: how often the worker is full
    // depends on the machine's load, not on the scene.
    const FSensorFrameWorkerWaitStats Waits = GetFrameWorkerWaitStats();
    Root->SetNumberField(TEXT("frame_worker_waits"), static_cast<double>(Waits.Waits));
    Root->SetNumberField(TEXT("frame_worker_wait_ms"), Waits.WaitSeconds * 1000.0);
    Root->SetNumberField(TEXT("frames_dropped_by_policy"), static_cast<double>(GetFramesDroppedByPolicy()));
    return Root;
}

bool FSensorFramePipeline::HoldsUndeliveredFrame()
{
    if (FrameWorker && FrameWorker->NumInFlight() > 0)
    {
        return true;
    }
    TArray<FReadbackQueueSlot> Slots;
    Source.GatherReadbackSlots(Slots);
    TArray<FReadbackEntrySnapshot> Entries;
    for (const FReadbackQueueSlot& Slot : Slots)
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
