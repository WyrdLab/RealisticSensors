#include "Core/SensorOutput.h"
#include "Core/SensorInterface.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorExportUtils.h"
#include "Core/RsNameRegistry.h"
#include "Core/LogCategories.h"
#include "Core/MainViewportSwitch.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalTimeSource.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Components/ActorComponent.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "UnrealClient.h"
#include "UObject/ObjectKey.h"

namespace
{
    // Game thread only, like Emit itself.
    TSet<FName> GUnknownSinksReported;
    // Per owner, re-armed at the owner's session start (Manual sensors have none: once).
    TSet<FObjectKey> GEmptyListOwnersReported;
    // A non-file sink's refusals, per (owner, sink) for the owner's session.
    TMap<TPair<FObjectKey, FName>, int64> GRefusalCounts;
    // What the sensors of a running session handed to their sink list, whatever the sinks did
    // with it: session key -> "Host/Sensor" -> output family -> count (NoteEmitted). Said at the
    // session's end, next to the refusal counts.
    TMap<uint64, TMap<FString, TMap<FString, int64>>> GEmittedCounts;
    // What every sensor_config.json records about a world's game viewport: its size (unset = none) and
    // whether it skips the world render (FRsMainViewportSwitch::IsWorldRenderSkipped).
    struct FGameViewportState
    {
        TOptional<FIntPoint> Size;
        bool bWorldRenderSkipped = false;
    };
    // The game viewport state every sensor_config.json of a running session records (session key ->
    // state): read at the session's first config, removed when the sinks are told the session ended.
    // See AddProvenance.
    TMap<uint64, FGameViewportState> GSessionGameViewports;
    // FSensorOutput::SetGameViewportOverrideForTest: while set, every fresh read returns it.
    bool bGameViewportOverridden = false;
    TOptional<FIntPoint> GGameViewportOverride;

    /** The size of World's own game viewport, or unset when it has none (a test world, a
     *  commandlet, an editor world). Not GEngine->GameViewport: that is another world's in PIE or
     *  with several worlds. */
    TOptional<FIntPoint> ReadGameViewport(const UWorld* World)
    {
        if (bGameViewportOverridden)
        {
            return GGameViewportOverride;
        }
        const UGameViewportClient* GameViewport = World ? World->GetGameViewport() : nullptr;
        if (!GameViewport || !GameViewport->Viewport)   // GetViewportSize leaves its out-param alone without one
        {
            return {};
        }
        FVector2D Size(0.0, 0.0);
        GameViewport->GetViewportSize(Size);
        return FIntPoint(FMath::RoundToInt(Size.X), FMath::RoundToInt(Size.Y));
    }

    /** World's own game viewport now: its size (ReadGameViewport) and whether it skips the world render. */
    FGameViewportState ReadGameViewportState(const UWorld* World)
    {
        return FGameViewportState{ReadGameViewport(World), FRsMainViewportSwitch::IsWorldRenderSkipped(World)};
    }

    /** Count one record of a sensor a running session holds. The family is the record's channel
     *  (a per-frame file's folder) or, for a sidecar and a table, its file stem; a table counts
     *  its ROWS, so the record that only opens or closes one counts nothing. */
    void NoteEmitted(const FSensorOutputRecord& Record)
    {
        if (Record.SessionKey == 0)
        {
            return;   // no session to say it at the end of (and nothing to bound the map by)
        }
        const bool bTable = Record.Table != ESensorRowTable::None;
        const FString& Family = bTable || !Record.HasFrame() ? Record.FileStem : Record.Channel;
        const int64 Amount = bTable ? Record.Payload->Num() : 1;
        GEmittedCounts.FindOrAdd(Record.SessionKey).FindOrAdd(Record.HostName / Record.SensorName).FindOrAdd(Family) += Amount;
    }

    FString OwnerLabel(FObjectKey OwnerKey)
    {
        const UObject* Owner = OwnerKey.ResolveObjectPtrEvenIfGarbage();   // named as a raw pointer would have been
        return Owner ? Owner->GetPathName() : FString(TEXT("(no owner)"));
    }

    /** The registered sink, or null with an Error ONCE per name — a misspelt or not-yet-loaded
     *  sink must be loud, and must not drown the log at capture rate. */
    FSensorSinkPtr FindSink(FName Name, FObjectKey OwnerKey)
    {
        FSensorSinkPtr Sink = FSensorSinkRegistry::Get().Find(Name);
        if (!Sink.IsValid() && !GUnknownSinksReported.Contains(Name))
        {
            GUnknownSinksReported.Add(Name);
            UE_LOG(LogRealisticSensors, Error,
                TEXT("SensorOutput: no sink is registered as '%s' (listed by %s); it is skipped "
                     "wherever it is listed — the other sinks in the list still receive output"),
                *Name.ToString(), *OwnerLabel(OwnerKey));
        }
        return Sink;
    }

    void ApplyIdentity(FSensorOutputRecord& Record, FSensorRecordIdentity&& Identity)
    {
        Record.HostName = MoveTemp(Identity.HostName);
        Record.SensorName = MoveTemp(Identity.SensorName);
        Record.ExportBasePath = MoveTemp(Identity.ExportBasePath);
        Record.SessionKey = Identity.SessionKey;
    }
}

// ============================================================================
// Identity + sink list
// ============================================================================

FSensorRecordIdentity FSensorOutput::ResolveIdentity(ISensorInterface& Sensor)
{
    FSensorRecordIdentity Identity;
    // The host name the running session admitted the sensor under — its folder's — for every
    // record of the session (S13 of the name registry: read once, FSensorCaptureDriver::FindHostName),
    // recorded as written once, where the sensor joined the session (NoteHostWritten). A sensor no
    // session holds (a Manual one; a World or Group one between sessions) is asked, and recorded,
    // per call (per record, for a record built from the sensor). No host: "Unknown", nothing recorded.
    // Test: RealisticSensors.Names.Lock.HostNameIsTheFolders.
    const UObject* SensorObject = Cast<UObject>(&Sensor);
    const FSensorCaptureDriver* Driver = FSensorInterfaceUtils::FindCaptureDriver(SensorObject);
    if (const FString* Cached = Driver ? Driver->FindHostName(SensorObject) : nullptr)
    {
        Identity.HostName = *Cached;   // the name its folder was written under, for the whole session (S9)
    }
    else if (const AActor* Host = FSensorInterfaceUtils::GetSensorHostActor(SensorObject))
    {
        // No session holds it (a Manual sensor, or one between sessions): asked, and recorded, now.
        Identity.HostName = FRsNameRegistry::NameForWriting(Host,
            FRsNameRegistry::WriteBySensor(ERsNameWriter::SensorHost, SensorObject));
    }
    else
    {
        Identity.HostName = TEXT("Unknown");   // no host: as before, nothing recorded
    }
    Identity.SensorName = Sensor.GetSensorName();
    Identity.ExportBasePath = Sensor.GetExportBasePath();
    // The running session that holds the sensor, if any: what a sink keeps per-session state
    // on (the file sink: which session started a table's file).
    Identity.SessionKey = Driver ? Driver->GetSessionKey() : 0;
    return Identity;
}

FSensorEmitTarget FSensorOutput::ResolveEmitTarget(ISensorInterface& Sensor)
{
    const UObject* Owner = nullptr;
    FSensorEmitTarget Target;
    Target.Sinks.Append(ResolveSinks(Sensor, Owner));
    Target.OwnerKey = FObjectKey(Owner);
    return Target;
}

// ============================================================================
// Resolution + fan-out
// ============================================================================

void FSensorOutput::AddProvenance(ISensorInterface& Sensor, FSensorMetadataBuilder& Builder)
{
    const UObject* Owner = nullptr;
    const TArray<FName>& Sinks = ResolveSinks(Sensor, Owner);
    TSharedPtr<FJsonObject> SinksObj = MakeShared<FJsonObject>();
    for (const FName& Name : Sinks)
    {
        TSharedPtr<FJsonObject> One = MakeShared<FJsonObject>();
        if (FSensorSinkPtr Sink = FSensorSinkRegistry::Get().Find(Name))
        {
            Sink->DescribeSession(*One);
        }
        else
        {
            One->SetBoolField(TEXT("registered"), false);   // FindSink's Error already names it, once
        }
        SinksObj->SetObjectField(Name.ToString(), One);
    }
    Builder.AddCustomObject(TEXT("sinks"), SinksObj);

    const UObject* SensorObject = Cast<UObject>(&Sensor);

    // RS ADR-0039 owner's decision 1: the world recorder captures at tick start and a controller
    // inside the tick, and the difference is written down. The owner of the driver that drives
    // the sensor says which; a sensor nothing drives (Manual) is captured wherever its caller
    // calls PerformCapture. Test: RealisticSensors.DrivenBy.CapturePointInConfig.
    // FIXME: segmentation (with instance output) writes a FRESH config at session end, so
    // capture_point there is the owner's configuration then — a controller's TickPolicy written
    // to Manual mid-session makes segmentation's closing config say "on_request" while the
    // session's other configs repeat their opening "tick_*". game_viewport had
    // the same flaw (the engine clears the viewport before the world's EndPlay ends the session)
    // and is pinned per session below; the proper version pins every session-describing field the
    // same way (testbed 2.1c T4 review #1).
    const ISensorCaptureDriverOwner* DriverOwner = nullptr;
    const FSensorCaptureDriver* Driver = FSensorInterfaceUtils::FindCaptureDriver(SensorObject, &DriverOwner);
    Builder.AddCustomField(TEXT("capture_point"), FString(DriverOwner ? DriverOwner->GetCapturePoint() : TEXT("caller")));

    // The backlog policy of the session that records the sensor (ESensorBacklogPolicy, testbed perf 3d decision 4), as
    // its capture driver handed it over (ISensorInterface::SetSessionBacklogPolicy), for EVERY sensor type: a reader
    // tells from any sensor's config which rule the session ran under, though only the frame worker stage and the DVS
    // act on it. "wait" outside a session. Written always. Test: RealisticSensors.BacklogPolicy.InEveryConfig.
    Builder.AddCustomField(TEXT("backlog_policy"), FString(RS::BacklogPolicyName(Sensor.GetSessionBacklogPolicy())));

    const UWorld* World = SensorObject ? SensorObject->GetWorld() : nullptr;

    // NOTE: the game window's size changes what a sensor renders (cause unknown), and a
    // windowed launch saves its size for every later run. This records it so two captures can be
    // told apart (the testbed's stages/scripts/golden_output.py refuses a mismatch); it is the guard,
    // not the fix. The sensor's OWN world's viewport (ReadGameViewport). Written always: null in a
    // world with no game viewport (test worlds, commandlets, editor worlds).
    // The value of a running session is the one read at its FIRST config, reused by every later
    // config of that session: at PIE stop or a -game window close the engine clears the game
    // viewport before the world's EndPlay ends the session, and a fresh read in a session-end
    // config (segmentation's) would write null beside the others' opening size.
    // Tests: RealisticSensors.Sink.ConfigRecordsGameViewport, .ConfigGameViewportIsTheSessions.
    const uint64 SessionKey = Driver ? Driver->GetSessionKey() : 0;
    const FGameViewportState* Pinned = SessionKey != 0 ? GSessionGameViewports.Find(SessionKey) : nullptr;
    const FGameViewportState ViewportState = Pinned ? *Pinned
        : SessionKey != 0 ? GSessionGameViewports.Add(SessionKey, ReadGameViewportState(World))
        : ReadGameViewportState(World);
    const TOptional<FIntPoint>& Viewport = ViewportState.Size;
    if (Viewport.IsSet())
    {
        TSharedPtr<FJsonObject> ViewportObj = MakeShared<FJsonObject>();
        ViewportObj->SetNumberField(TEXT("width"), Viewport->X);
        ViewportObj->SetNumberField(TEXT("height"), Viewport->Y);
        Builder.AddCustomObject(TEXT("game_viewport"), ViewportObj);
    }
    else
    {
        Builder.AddCustomNull(TEXT("game_viewport"));
    }

    // A game viewport that skips the world render changes the cube sensor's images (MainViewportSwitch.h
    // NOTE), so a config written then says so. The sensor's OWN world's viewport flag, whoever set it
    // (rs.MainViewport.Render sets only GEngine->GameViewport; a Blueprint's SetEnableWorldRendering and
    // a loading screen set the same flag). Pinned with game_viewport above: a session's configs all
    // record the state at its first, the session-end ones included (segmentation and the cube write
    // fresh ones), so a switch flipped mid-session reaches none of them (the switch warns:
    // FRsMainViewportSwitch::NoteSwitchValue). Written always, true or false (until testbed perf 3d step 7 it was
    // written only when false, to spare the testbed's goldens; a config without it rendered).
    // Test: RealisticSensors.Sink.ConfigRecordsMainViewportFromItsWorld.
    Builder.AddCustomField(TEXT("main_viewport_rendered"), !ViewportState.bWorldRenderSkipped);

    const UThermalWorldSubsystem* Thermal = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    const IThermalTimeSource* TimeOwner = Thermal ? Thermal->GetTimeSource() : nullptr;
    Builder.AddCustomField(TEXT("time_owner"), TimeOwner ? TimeOwner->GetSourceName() : FString(TEXT("RS")));
    // Written always (a writer never leaves a field out): with no thermal subsystem, the default.
    // NOTE: wrapped in FString on purpose — a bare `const TCHAR*` binds AddCustomField's BOOL
    // overload (pointer-to-bool is a standard conversion and beats FString's constructor).
    Builder.AddCustomField(TEXT("owner_physics_clock"), FString(UThermalWorldSubsystem::OwnerPhysicsClockName(
        Thermal ? Thermal->GetOwnerPhysicsClock() : EThermalOwnerPhysicsClock::FollowOwner)));
}

bool FSensorOutput::HasRunningSessionConfigs()
{
    return GSessionGameViewports.Num() > 0;
}

void FSensorOutput::SetGameViewportOverrideForTest(TOptional<FIntPoint> Size)
{
    bGameViewportOverridden = true;
    GGameViewportOverride = Size;
}

void FSensorOutput::ClearGameViewportOverrideForTest()
{
    bGameViewportOverridden = false;
    GGameViewportOverride.Reset();
}

const TArray<FName>& FSensorOutput::ResolveSinks(ISensorInterface& Sensor, const UObject*& OutOwner)
{
    FSensorCommonSettings& Settings = Sensor.GetCommonSettings();
    UObject* SensorObj = Cast<UObject>(&Sensor);
    OutOwner = SensorObj;

    // The owner the sensor's MODE names (FSensorInterfaceUtils::FindOwnerByMode, the one mode
    // ladder): World -> the world subsystem when the world has one; Group -> the sensor's
    // target controller.
    // NOTE: by mode alone, not FSensorInterfaceUtils::FindCaptureDriver's "the running session
    // that holds it wins": a session sensor whose mode was written to Manual (detach_sensor does,
    // before the sensor closes its session) emits to its OWN list from then on.
    // FIXME: so part of the TAIL of a sensor detached mid-session goes to the wrong list. What it
    // captured in the session and exports after its mode was written is drained AFTER the change.
    // Every record of a camera frame carries the list it was captured under (UCameraSensorBase's
    // per-frame settings, FCameraFrameSettings: the images and metadata of RGB, depth, optical flow
    // with its .flo, segmentation and thermal, and the DVS's source RGB, event files, visualization
    // and metadata), so those go to the session's list. Still resolved HERE, after the change, and
    // handed to the sensor's own list — "files" by default, though the session's list may not hold
    // it, and never the session's other sinks: every sensor's final sensor_config.json,
    // segmentation's instance_map.json, the IMU table's closing record, the DVS diagnostic table's
    // closing record, and the cube sensor's faces and metadata (its own rendezvous, no per-frame
    // copy). Frames captured in a session belong to that session's sinks: the proper version
    // resolves every record of a frame from the list it was CAPTURED under (the cube is left), and
    // the session's own records from the session's (or the sensor closes its session before its
    // mode changes).
    const FSensorModeOwner ByMode = FSensorInterfaceUtils::FindOwnerByMode(SensorObj);
    if (ByMode.World)
    {
        OutOwner = ByMode.World;
        return ByMode.World->Sinks;
    }
    if (ByMode.Controller)
    {
        OutOwner = ByMode.Controller;
        return ByMode.Controller->Sinks;
    }

    // NOTE: Manual, or the owner up the ladder is missing (a Group sensor with no controller, a
    // World sensor in a world without the subsystem): the sensor's own list applies, so its
    // output still goes somewhere configured rather than nowhere.
    return Settings.Sinks;
}

FSensorEmitResult FSensorOutput::FanOut(TConstArrayView<FName> Sinks, FObjectKey OwnerKey, const FSensorOutputRecord& Record)
{
    check(Record.Payload.IsValid());

    FSensorEmitResult Result;
    if (Sinks.Num() == 0)
    {
        // Legal, and loud once: a recorder that writes nothing looks exactly like one that
        // captured nothing.
        if (!GEmptyListOwnersReported.Contains(OwnerKey))
        {
            GEmptyListOwnersReported.Add(OwnerKey);
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("SensorOutput: %s lists no sinks; its output is not written or published anywhere"),
                *OwnerLabel(OwnerKey));
        }
        return Result;
    }

    const FName FileSink(RS::FileSinkName);
    for (const FName& Name : Sinks)
    {
        FSensorSinkPtr Sink = FindSink(Name, OwnerKey);
        if (!Sink.IsValid())
        {
            continue;
        }
        if (Sink->Consume(Record))
        {
            Result.Accepted.Add(Name);
            // A table's rows: what a sink that keeps the table as a file has done with them.
            FSensorTableAccount Account;
            if (Record.Table != ESensorRowTable::None && Sink->GetTableAccount(Record, Account))
            {
                Result.TableAccounts.Emplace(Name, Account);
            }
            continue;
        }
        Result.Refused.Add(Name);

        // The file sink's failures are reported where they happen (a queue-full skip or a
        // failed async write warns in FSensorExportUtils; a synchronous one is reported by its
        // emitter). Any other sink's refusals are ITS business: counted, logged once per
        // session, never reported as a file failure.
        if (Name != FileSink)
        {
            int64& Count = GRefusalCounts.FindOrAdd(TPair<FObjectKey, FName>(OwnerKey, Name));
            if (Count++ == 0)
            {
                UE_LOG(LogRealisticSensors, Log,
                    TEXT("SensorOutput: sink '%s' refused %s (listed by %s); further refusals this "
                         "session are counted"),
                    *Name.ToString(), *Record.GetRelativeFilePath(), *OwnerLabel(OwnerKey));
            }
        }
    }
    return Result;
}

FSensorEmitResult FSensorOutput::Emit(ISensorInterface& Sensor, const FSensorOutputRecord& Record)
{
    // FanOut's check, BEFORE NoteEmitted reads a Rows record's row count from the payload: that
    // read made a payload-less Rows record a null dereference instead of this check (testbed 2.1i).
    check(Record.Payload.IsValid());
    const UObject* Owner = nullptr;
    const TArray<FName>& Sinks = ResolveSinks(Sensor, Owner);
    NoteEmitted(Record);
    return FanOut(Sinks, FObjectKey(Owner), Record);
}

FSensorEmitResult FSensorOutput::Emit(const FSensorEmitTarget& Target, const FSensorOutputRecord& Record)
{
    check(Record.Payload.IsValid());   // before NoteEmitted, as in Emit with a sensor
    NoteEmitted(Record);
    return FanOut(Target.Sinks, Target.OwnerKey, Record);
}

FSensorEmitResult FSensorOutput::EmitSession(const USensorWorldSubsystem& World, const FSensorOutputRecord& Record)
{
    return FanOut(World.Sinks, FObjectKey(&World), Record);
}

FString FSensorOutput::EmitFrameImage(ISensorInterface& Sensor, const FSensorTimingInfo& Timing,
    const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
    int32 Width, int32 Height, ESensorPixelEncoding Encoding, const TOptional<FSensorCameraIntrinsics>& Camera,
    EImageExportFormat Format, int32 Quality)
{
    FSensorOutputRecord Record = MakeFrameImageRecord(Sensor, Timing, Channel, Extension, MoveTemp(Payload),
        Width, Height, Encoding, Format, Quality);
    Record.CameraIntrinsics = Camera;
    return EmitForManifest(Sensor, Record);
}

FString FSensorOutput::EmitFrameImage(const FSensorRecordIdentity& Identity, const FSensorEmitTarget& Target,
    const FSensorTimingInfo& Timing, const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
    int32 Width, int32 Height, ESensorPixelEncoding Encoding, const TOptional<FSensorCameraIntrinsics>& Camera,
    EImageExportFormat Format, int32 Quality)
{
    FSensorOutputRecord Record = MakeFrameImageRecord(Identity, Timing, Channel, Extension, MoveTemp(Payload),
        Width, Height, Encoding, Format, Quality);
    Record.CameraIntrinsics = Camera;
    return EmitForManifest(Target, Record);
}

FString FSensorOutput::EmitFrameData(ISensorInterface& Sensor, const FSensorTimingInfo& Timing,
    const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
    ESensorDataEncoding Encoding, bool bAllowEmpty)
{
    return EmitForManifest(Sensor,
        MakeFrameDataRecord(Sensor, Timing, Channel, Extension, MoveTemp(Payload), Encoding, bAllowEmpty));
}

FString FSensorOutput::EmitFrameData(const FSensorRecordIdentity& Identity, const FSensorEmitTarget& Target,
    const FSensorTimingInfo& Timing, const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
    ESensorDataEncoding Encoding, bool bAllowEmpty)
{
    return EmitForManifest(Target,
        MakeFrameDataRecord(Identity, Timing, Channel, Extension, MoveTemp(Payload), Encoding, bAllowEmpty));
}

FString FSensorOutput::EmitForManifest(ISensorInterface& Sensor, const FSensorOutputRecord& Record)
{
    // NOTE: queued, not synchronous (Record.bSynchronous stays false), as every image and data
    // file always was: the world's Manual `capture` has its files on disk at return because it
    // flushes the export queue after the capture (USensorWorldSubsystem::CaptureManual), not
    // because each write blocks.
    return Emit(Sensor, Record).WasAcceptedBy(FName(RS::FileSinkName)) ? Record.GetRelativeFilePath() : FString();
}

FString FSensorOutput::EmitForManifest(const FSensorEmitTarget& Target, const FSensorOutputRecord& Record)
{
    // NOTE: queued, as EmitForManifest with a sensor.
    return Emit(Target, Record).WasAcceptedBy(FName(RS::FileSinkName)) ? Record.GetRelativeFilePath() : FString();
}

void FSensorOutput::NotifySessionStarted(const TArray<FName>& Sinks, const UObject* Owner, const FSensorSinkSession& Session)
{
    // Re-arm the owner's once-per-session diagnostics.
    GEmptyListOwnersReported.Remove(FObjectKey(Owner));
    for (auto It = GRefusalCounts.CreateIterator(); It; ++It)
    {
        if (It.Key().Key == FObjectKey(Owner))
        {
            It.RemoveCurrent();
        }
    }

    for (const FName& Name : Sinks)
    {
        if (FSensorSinkPtr Sink = FindSink(Name, FObjectKey(Owner)))
        {
            Sink->OnSessionStarted(Session);
        }
    }
}

void FSensorOutput::NotifySessionEnded(const TArray<FName>& Sinks, const UObject* Owner, const FSensorSinkSession& Session)
{
    for (auto It = GRefusalCounts.CreateIterator(); It; ++It)
    {
        if (It.Key().Key == FObjectKey(Owner))
        {
            UE_LOG(LogRealisticSensors, Log,
                TEXT("SensorOutput: sink '%s' refused %lld record(s) in the session at %s (listed by %s)"),
                *It.Key().Value.ToString(), It.Value(), *Session.OutputRoot, *OwnerLabel(FObjectKey(Owner)));
            It.RemoveCurrent();
        }
    }

    // What each sensor of the session handed to its sink list: one line per sensor. The one
    // account of a session's output that does not depend on a sink — a list without "files"
    // leaves no file to count, and a sink that is listed but not registered counts nothing
    // (the testbed's stages/scripts/verify_sink_routing.py reads these lines; keep the format in step with it).
    // Test: RealisticSensors.Sink.EmittedRecordsAreSaidAtSessionEnd.
    if (TMap<FString, TMap<FString, int64>>* BySensor = GEmittedCounts.Find(Session.SessionKey))
    {
        BySensor->KeySort(TLess<FString>());
        for (TPair<FString, TMap<FString, int64>>& Sensor : *BySensor)
        {
            Sensor.Value.KeySort(TLess<FString>());
            int64 Total = 0;
            FString Families;
            for (const TPair<FString, int64>& Family : Sensor.Value)
            {
                Total += Family.Value;
                Families += FString::Printf(TEXT(" %s=%lld"), *Family.Key, Family.Value);
            }
            UE_LOG(LogRealisticSensors, Log,
                TEXT("SensorOutput: session at %s: '%s' emitted %lld record(s) to its sink list:%s"),
                *Session.OutputRoot, *Sensor.Key, Total, *Families);
        }
        GEmittedCounts.Remove(Session.SessionKey);
    }
    // After every sensor's final config: the session's game viewport is no longer anyone's.
    GSessionGameViewports.Remove(Session.SessionKey);

    for (const FName& Name : Sinks)
    {
        if (FSensorSinkPtr Sink = FindSink(Name, FObjectKey(Owner)))
        {
            Sink->OnSessionEnded(Session);
        }
    }
}

// ============================================================================
// Record builders
// ============================================================================
//
// NOTE: a record carries its Timing's CaptureStartNs / CaptureEndNs — exactly what the same
// frame's metadata file (PopulateFrameMetadata -> SetCaptureTime) and TrackedActors write as
// capture_start_ns / capture_end_ns (ADR-0034). One convention for
// files and records alike.

FSensorOutputRecord FSensorOutput::MakeFrameRecord(ISensorInterface& Sensor, const FSensorTimingInfo& Timing,
    const FString& Channel, const FString& Extension, FSensorPayloadRef Payload)
{
    return MakeFrameRecord(ResolveIdentity(Sensor), Timing, Channel, Extension, MoveTemp(Payload));
}

FSensorOutputRecord FSensorOutput::MakeFrameRecord(FSensorRecordIdentity Identity, const FSensorTimingInfo& Timing,
    const FString& Channel, const FString& Extension, FSensorPayloadRef Payload)
{
    FSensorOutputRecord Record;
    ApplyIdentity(Record, MoveTemp(Identity));
    Record.FrameNumber = Timing.FrameNumber;
    Record.CaptureStartNs = Timing.CaptureStartNs;
    Record.CaptureEndNs = Timing.CaptureEndNs;
    Record.Channel = Channel;
    Record.Extension = Extension;
    Record.Payload = MoveTemp(Payload);
    return Record;
}

FSensorOutputRecord FSensorOutput::MakeFrameImageRecord(ISensorInterface& Sensor, const FSensorTimingInfo& Timing,
    const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
    int32 Width, int32 Height, ESensorPixelEncoding Encoding, EImageExportFormat Format, int32 Quality)
{
    return MakeFrameImageRecord(ResolveIdentity(Sensor), Timing, Channel, Extension, MoveTemp(Payload),
        Width, Height, Encoding, Format, Quality);
}

FSensorOutputRecord FSensorOutput::MakeFrameImageRecord(FSensorRecordIdentity Identity, const FSensorTimingInfo& Timing,
    const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
    int32 Width, int32 Height, ESensorPixelEncoding Encoding, EImageExportFormat Format, int32 Quality)
{
    checkf(IsPixelEncodingOfKind(Encoding, Payload->GetKind()),
        TEXT("MakeFrameImageRecord: channel '%s' tags its pixels with an encoding (%d) of another payload kind (%d)"),
        *Channel, static_cast<int32>(Encoding), static_cast<int32>(Payload->GetKind()));
    FSensorOutputRecord Record = MakeFrameRecord(MoveTemp(Identity), Timing, Channel, Extension, MoveTemp(Payload));
    Record.Width = Width;
    Record.Height = Height;
    Record.Encoding = Encoding;
    Record.ImageFormat = Format;
    Record.Quality = Quality;
    return Record;
}

FSensorOutputRecord FSensorOutput::MakeFrameDataRecord(ISensorInterface& Sensor, const FSensorTimingInfo& Timing,
    const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
    ESensorDataEncoding Encoding, bool bAllowEmpty)
{
    return MakeFrameDataRecord(ResolveIdentity(Sensor), Timing, Channel, Extension, MoveTemp(Payload), Encoding,
        bAllowEmpty);
}

FSensorOutputRecord FSensorOutput::MakeFrameDataRecord(FSensorRecordIdentity Identity, const FSensorTimingInfo& Timing,
    const FString& Channel, const FString& Extension, FSensorPayloadRef Payload,
    ESensorDataEncoding Encoding, bool bAllowEmpty)
{
    checkf(Encoding != ESensorDataEncoding::None && IsDataEncodingOfKind(Encoding, Payload->GetKind()),
        TEXT("MakeFrameDataRecord: channel '%s' tags its bytes with a data encoding (%d) that does not go with its payload kind (%d)"),
        *Channel, static_cast<int32>(Encoding), static_cast<int32>(Payload->GetKind()));
    FSensorOutputRecord Record = MakeFrameRecord(MoveTemp(Identity), Timing, Channel, Extension, MoveTemp(Payload));
    Record.DataEncoding = Encoding;
    Record.bAllowEmpty = bAllowEmpty;
    return Record;
}

FSensorOutputRecord FSensorOutput::MakeRowsRecord(ISensorInterface& Sensor, const FSensorTimingInfo* Timing,
    ESensorRowTable Table, const FString& FileStem, FSensorRows&& Rows)
{
    checkf(Table != ESensorRowTable::None, TEXT("MakeRowsRecord: '%s' names no table"), *FileStem);
    FSensorOutputRecord Record;
    ApplyIdentity(Record, ResolveIdentity(Sensor));
    if (Timing)
    {
        Record.FrameNumber = Timing->FrameNumber;
        Record.CaptureStartNs = Timing->CaptureStartNs;
        Record.CaptureEndNs = Timing->CaptureEndNs;
    }
    Record.FileStem = FileStem;
    Record.Extension = TEXT("csv");
    Record.Table = Table;
    Record.Payload = FSensorPayload::MakeRows(MoveTemp(Rows));
    return Record;
}

FSensorOutputRecord FSensorOutput::MakeSidecarRecord(ISensorInterface& Sensor,
    const FString& FileStem, const FString& Extension, FSensorPayloadRef Payload)
{
    FSensorOutputRecord Record;
    ApplyIdentity(Record, ResolveIdentity(Sensor));
    Record.FileStem = FileStem;
    Record.Extension = Extension;
    Record.Payload = MoveTemp(Payload);
    return Record;
}

FSensorOutputRecord FSensorOutput::MakeSessionFrameRecord(const FString& SessionPath, const FSensorTimingInfo& Timing,
    const FString& Channel, const FString& Extension, FSensorPayloadRef Payload)
{
    FSensorOutputRecord Record;
    Record.ExportBasePath = SessionPath;
    Record.FrameNumber = Timing.FrameNumber;
    Record.CaptureStartNs = Timing.CaptureStartNs;
    Record.CaptureEndNs = Timing.CaptureEndNs;
    Record.Channel = Channel;
    Record.Extension = Extension;
    Record.Payload = MoveTemp(Payload);
    return Record;
}
