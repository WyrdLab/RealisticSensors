#include "Core/RsNameRegistry.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterface.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorSink.h"
#include "Core/RsNameLedger.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/MeshComponent.h"
#include "Control/PropertyTrackerActor.h"
#include "Control/SensorCaptureDriver.h"   // FSensorCaptureDriver, ISensorCaptureDriverOwner, FSensorExportClaims
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"  // the world's ledger; the class default's Sinks and bExportActorMetadata
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Utilities/RsActorNames.h"        // GetRsName: the silent read, for a sink's address of the host

FString FRsNameRegistry::NameForLookup(const AActor* Actor)
{
    if (!Actor) { return TEXT("Unknown"); }
    // The rule (owner's decision 2026-09-25): a usable RS_Name, else the FULL internal name,
    // path-sanitized. Test: RealisticSensors.Export.ActorFolderIsRsNameOrFullName.
    // NOTE: never the editor label: GetActorLabel() does not exist in a cooked build, so the label
    // rung made one level export under different host folders and different TrackedActors names per
    // build, and stripping the FName's suffix put BP_X_C_0 and BP_X_C_1 into one folder.
    // NOTE: GetRsActorName logs a refused tag once per actor (an Error for an unsafe value, a Warning
    // for a malformed one); NameForWriting reads through here and logs the same. A reader that judges
    // OTHER actors' names uses the silent FRsActorNames::GetRsName instead.
    FString Name;
    if (!FSensorExportUtils::GetRsActorName(Actor, Name))
    {
        Name = Actor->GetName();
    }
    return FSensorExportUtils::SanitizePathName(Name);
}

FString FRsNameRegistry::NameForWriting(const AActor* Actor, const FRsNameWrite& Write)
{
    return NameForWriting(Actor, Write, NameForLookup(Actor));
}

FString FRsNameRegistry::NameForWriting(const AActor* Actor, const FRsNameWrite& Write, const FString& Name)
{
    if (Actor)
    {
        if (FRsNameLedger* Ledger = LedgerOf(Actor->GetWorld()))
        {
            Ledger->Note(Actor, Name, Write);
        }
    }
    return Name;
}

FRsNameWrite FRsNameRegistry::WriteBy(ERsNameWriter Writer, const FSensorCaptureDriver& Driver,
    const ISensorCaptureDriverOwner& Owner)
{
    FRsNameWrite Write;
    Write.Writer = Writer;
    Write.Owner = Owner.GetNameOwner();
    Write.SessionKey = Driver.GetSessionKey();
    Write.Namespace = Driver.GetNameNamespace();
    Write.By = &Owner;
    return Write;
}

FRsNameWrite FRsNameRegistry::WriteBySensor(ERsNameWriter Writer, const UObject* SensorObject)
{
    const ISensorCaptureDriverOwner* Owner = nullptr;
    const FSensorCaptureDriver* Driver = FSensorInterfaceUtils::FindCaptureDriver(SensorObject, &Owner);
    if (Driver && Owner && Driver->HoldsInRunningSession(SensorObject))
    {
        return WriteBy(Writer, *Driver, *Owner);
    }
    // No running session holds it: a Manual sensor, or a World or Group one between sessions. What it
    // writes now lands in its own folder, under no session's key.
    FRsNameWrite Write;
    Write.Writer = Writer;
    Write.Owner = Owner ? Owner->GetNameOwner() : ERsNameOwner::Manual;
    if (const ISensorInterface* Sensor = Cast<ISensorInterface>(const_cast<UObject*>(SensorObject)))
    {
        Write.Namespace = FSensorExportClaims::FolderKey(Sensor->GetExportBasePath());
    }
    return Write;
}

const TCHAR* FRsNameRegistry::WriterKey(ERsNameWriter Writer)
{
    switch (Writer)
    {
    case ERsNameWriter::SensorHost:           return TEXT("sensor_host");
    case ERsNameWriter::TrackedActor:         return TEXT("tracked_actor");
    case ERsNameWriter::PropertyTracker:      return TEXT("property_tracker");
    case ERsNameWriter::SegmentationInstance: return TEXT("segmentation_instance");
    case ERsNameWriter::ThermalStencil:       return TEXT("thermal_stencil");
    default:                                  return TEXT("unknown");
    }
}

const TCHAR* FRsNameRegistry::OwnerKey(ERsNameOwner Owner)
{
    switch (Owner)
    {
    case ERsNameOwner::World:      return TEXT("world");
    case ERsNameOwner::Controller: return TEXT("controller");
    default:                       return TEXT("manual");
    }
}

FRsNameLedger* FRsNameRegistry::LedgerOf(const UWorld* World)
{
    // Game worlds only (the subsystem exists only there): nothing records in an editor world.
    if (!World || !World->IsGameWorld())
    {
        return nullptr;
    }
    USensorWorldSubsystem* WorldSubsystem = World->GetSubsystem<USensorWorldSubsystem>();
    return WorldSubsystem ? &WorldSubsystem->GetNameLedger() : nullptr;
}

// ============================================================================
// The predictions the audit asks (owner's decision 2026-10-19, Q-B): what a writer MIGHT write (its
// scope) and what it WILL write (what it refuses), and where (Q-C)
// ============================================================================

namespace
{
    /** Does a segmentation sensor that labels by the tag prefix LabelPrefix (its world's, trimmed) label this actor
     *  by its TAG? The sensor's own test (USemanticSegmentationSensor::ActorCarriesLabelTag). */
    bool CarriesLabelTag(const AActor* Actor, const FString& LabelPrefix)
    {
        return USemanticSegmentationSensor::ActorCarriesLabelTag(Actor, LabelPrefix);
    }

    /** The label tag prefix of Actor's world, trimmed (USensorWorldSubsystem::ResolveLabelTagPrefix: the recorder's,
     *  or in an editor world the class default's). Every segmentation sensor labels by it, and by nothing else: labels
     *  come only from tags, one prefix per world, and a sensor whose own prefix is another one is refused at its start
     *  (RS ADR-0051 decisions 2 and 3). */
    FString WorldLabelPrefix(const AActor* Actor)
    {
        return USensorWorldSubsystem::ResolveLabelTagPrefix(Actor).TrimStartAndEnd();
    }

    /** The thermal tag prefix a thermal sensor has unless it is given another (FThermalConfig's
     *  default, `RS_Thermal=`): read from the config, never spelled here. */
    const FString& DefaultThermalTagPrefix()
    {
        static const FString Prefix = FThermalConfig().ThermalTagPrefix;
        return Prefix;
    }

    /** The ACTOR's half of a stencil allocation: does it carry a tag of the thermal tag prefix
     *  Prefix (UThermalSensor::FindThermalOverrideTag, the bind path's own test) and have a mesh
     *  component — the two gates of UThermalSensor::ApplyThermalOverrideToActor? False for an empty
     *  prefix (ParseRsTag refuses an empty key; the IsEmpty test only says so here).
     *  NOTE: "a mesh component" is ANY UMeshComponent of the actor, editor-only ones included — an
     *  editor-only proxy mesh, the grass mesh components of a landscape — so an actor whose only
     *  meshes are such can come into and go out of the exported scope as those components come and
     *  go. It is the same test ApplyThermalOverrideToActor allocates by, on purpose: the scope says
     *  what the sensor would write. */
    bool CarriesThermalTagOnAMesh(const AActor* Actor, const FString& Prefix)
    {
        FString Value;
        if (Prefix.IsEmpty() || !UThermalSensor::FindThermalOverrideTag(Actor, Prefix, Value))
        {
            return false;
        }
        TArray<UMeshComponent*> Meshes;
        Actor->GetComponents<UMeshComponent>(Meshes);
        return Meshes.Num() > 0;
    }

    /** A sensor component's common settings, read through its interface (GetCommonSettings has no
     *  const form); null when the native interface is not there.
     *  NOTE: ImplementsInterface is true for a class that implements USensorInterface only in
     *  Blueprint, and the native Cast is null for it (no ISensorInterface vtable): every caller checks.
     *  Such a component MIGHT be a host (HostsASensor asks ImplementsInterface) and is never a WILL
     *  — no driver can capture it through the native interface either. No test builds one: a
     *  Blueprint-implemented interface is not constructible from a C++ test. */
    const FSensorCommonSettings* SettingsOf(const UObject* Sensor)
    {
        ISensorInterface* Interface = Cast<ISensorInterface>(const_cast<UObject*>(Sensor));
        return Interface ? &Interface->GetCommonSettings() : nullptr;
    }

    /**
     * Would this thermal sensor allocate a stencil for Actor — turn custom depth on for its meshes
     * and give them a stencil of its own? The tightest predicate the EDITOR world supports: the
     * sensor is in Stencil source mode with a thermal tag prefix (UThermalSensor::Rescan allocates
     * only then, for every actor of the world, whatever the sensor's control mode), and the actor
     * carries that prefix's tag and has a mesh component (CarriesThermalTagOnAMesh).
     * NOTE: an OVER-approximation where the play world decides — ApplyThermalOverrideToActor
     * allocates nothing for a tag value that gives stencil mode nothing to draw, for a mesh whose stencil is set and
     * unique (it is reused), or once the 255 stencil ids are spent; a sensor with bAutoLabelOnInit
     * false does not Rescan at init (UThermalSensor::InitializeSensor), so only a later rescan of
     * the actor allocates; a sensor that is never initialized allocates nothing. Over is the safe
     * side: such an actor is in the exported scope, and — when the sensor writes its config — such
     * a pair is `shared`. What play time adds (a tag, a mesh, a sensor) is the end of the render's.
     * Tests: RealisticSensors.Names.Predict.EachWriter, RealisticSensors.ActorNames.ExportedScope.CustomThermalPrefixOfAStencilSensor.
     */
    bool AllocatesStencilFor(const UThermalSensor* Thermal, const AActor* Actor)
    {
        return Thermal->Config.SourceMode == EThermalSourceMode::Stencil
            && CarriesThermalTagOnAMesh(Actor, Thermal->Config.ThermalTagPrefix);
    }

    /** ...and write Actor's export name in its sensor_config.json `stencil_allocations[].actor_name`:
     *  AllocatesStencilFor, and the sensor writes its sensor_config.json (bExportConfigMetadata) — the
     *  rule the thermal stencil sites record by (FRsNameRegistry::NameForWriting only then).
     *  NOTE: over-approximates, beyond AllocatesStencilFor's NOTE, a sensor whose sink list has no
     *  `files` sink: nothing writes its sensor_config.json then (ADR-0040: the file sink is the one
     *  writer). */
    bool WritesStencilAllocationFor(const UThermalSensor* Thermal, const AActor* Actor)
    {
        const FSensorCommonSettings* Settings = SettingsOf(Thermal);
        return Settings && Settings->bExportConfigMetadata && AllocatesStencilFor(Thermal, Actor);
    }

    /** Does a Stencil-mode thermal sensor of the level allocate a stencil for Actor's mesh (and so write it in its
     *  stencil_allocations)? */
    bool AnyThermalAllocatesStencilFor(const AActor* Actor, const FRsWorldSensors& Sensors)
    {
        for (const UThermalSensor* Thermal : Sensors.Thermal)
        {
            if (AllocatesStencilFor(Thermal, Actor))
            {
                return true;
            }
        }
        return false;
    }

    /** Would this segmentation sensor of the level write Actor in its instance map? It writes one
     *  (Config.bEnableInstanceOutput: the class default writes none, SemanticSegmentationSensor.h)
     *  and registers the actor: a tag of its world's label prefix labels it (RS ADR-0051: labels come only from
     *  tags; a stencil a mesh shows, a thermal sensor's private number included, is no label). */
    bool WritesInstanceFor(const USemanticSegmentationSensor* Seg, const AActor* Actor)
    {
        return Seg->Config.bEnableInstanceOutput && CarriesLabelTag(Actor, WorldLabelPrefix(Actor));
    }

    bool IsSensorComponent(const UActorComponent* Component)
    {
        return Component && Component->GetClass()->ImplementsInterface(USensorInterface::StaticClass());
    }

    bool HostsASensor(const AActor* Actor)
    {
        for (const UActorComponent* Component : Actor->GetComponents())
        {
            if (IsSensorComponent(Component))
            {
                return true;
            }
        }
        return false;
    }

    /** The world recorder whose settings a prediction reads: in a GAME world the world's own
     *  USensorWorldSubsystem (a session-start audit, a packaged Check: its Sinks and
     *  bExportActorMetadata as play set them); in an editor world, where none exists, the class
     *  default — what a world session of the level would start with. */
    const USensorWorldSubsystem* RecorderOf(const UObject* InWorld)
    {
        const UWorld* World = InWorld ? InWorld->GetWorld() : nullptr;
        if (World && World->IsGameWorld())
        {
            if (const USensorWorldSubsystem* Live = World->GetSubsystem<USensorWorldSubsystem>())
            {
                return Live;
            }
        }
        return GetDefault<USensorWorldSubsystem>();
    }

    /** The controller that would drive a Group sensor (FSensorInterfaceUtils::GetTargetController,
     *  as the level holds it); null when the level holds none. */
    const USensorController* DrivingControllerOf(const UActorComponent* Component, const FSensorCommonSettings& Settings)
    {
        return FSensorInterfaceUtils::GetTargetController(Settings, Component->GetOwner());
    }

    /** Is this sensor component of the level driven — does it write at all? World (the world
     *  session) and Manual (its own exports) are; a Group one only when the level holds the
     *  controller it would register with (main session's decision, section 0: "not driven: no
     *  predicted write"). The WILL half of every sensor writer; MightWrite does not ask it (a
     *  controller can arrive at play). */
    bool IsDriven(const UObject* SensorObject)
    {
        const UActorComponent* Component = Cast<UActorComponent>(SensorObject);
        const FSensorCommonSettings* Settings = SettingsOf(SensorObject);
        if (!Component || !Settings)
        {
            return false;   // the native interface is not there (SettingsOf's NOTE): nothing writes through it
        }
        return Settings->ControlMode != ESensorControlMode::Group || DrivingControllerOf(Component, *Settings) != nullptr;
    }

    /** Where a write by SensorObject (a DRIVEN sensor component of the level) lands, as its mode says
     *  (FRsNameRegistry::PredictNamespaces). bWithSinks: a SensorHost write, which also lands in the
     *  world-wide namespace of each name-addressed sink in the sensor's list, with the host as that
     *  sink spells it (Host: whose name the sink would address). An undriven Group sensor adds nothing. */
    void AddSensorNamespaces(const UObject* SensorObject, const AActor* Host, bool bWithSinks, TArray<FRsPredictedNamespace>& Out)
    {
        ISensorInterface* Sensor = Cast<ISensorInterface>(const_cast<UObject*>(SensorObject));
        const UActorComponent* Component = Cast<UActorComponent>(SensorObject);
        if (!Sensor || !Component)
        {
            return;
        }
        auto Add = [&Out](FString Namespace, FString SpelledHost)
        {
            if (!Out.ContainsByPredicate([&Namespace](const FRsPredictedNamespace& P) { return P.Namespace == Namespace; }))
            {
                Out.Add({ MoveTemp(Namespace), MoveTemp(SpelledHost) });
            }
        };
        const FSensorCommonSettings& Settings = Sensor->GetCommonSettings();
        const TArray<FName>* Sinks = nullptr;
        switch (Settings.ControlMode)
        {
        case ESensorControlMode::World:
            Add(FRsNameRegistry::WorldSessionNamespace(), FString());
            Sinks = &RecorderOf(Component)->Sinks;
            break;
        case ESensorControlMode::Group:
            if (const USensorController* Controller = DrivingControllerOf(Component, Settings))
            {
                // The key the controller's driver computes from the same root at BeginSession
                // (GetResolvedOutputPath is ResolveOutputPath(OutputPath); FSensorCaptureDriver::GetNameNamespace).
                // Test: RealisticSensors.Names.Audit.PredictedControllerKeyIsTheDriversNamespace.
                Add(FSensorExportClaims::FolderKey(FSensorInterfaceUtils::ResolveOutputPath(Controller->OutputPath)), FString());
                Sinks = &Controller->Sinks;
            }
            break;
        default:
            // A Manual sensor's own folder, as WriteBySensor records it; no session's sink list.
            Add(FSensorExportClaims::FolderKey(Sensor->GetExportBasePath()), FString());
            break;
        }
        if (!bWithSinks || !Sinks)
        {
            return;
        }
        // The address a name-addressed sink gives the sensor's records under its host's name (the
        // silent read: a prediction spends no bad-tag Error), and how it spells the host alone — the
        // join write's reading (FSensorCaptureDriver's ExportNameAddresses). The file sink has none.
        bool bHasRsName = false;
        const FString HostName = FRsActorNames::GetRsName(Host, bHasRsName);
        for (const FName& SinkName : *Sinks)
        {
            // NOTE: asking a sink for an address CREATES it on first use (FSensorSinkRegistry::Find),
            // once per process. The ros sink's factory (RealisticSensorsROSModule.cpp) then reads its
            // settings, fixed for the process from then on; logs a Warning when TempoROS's clock server is
            // on (bPublishClock), an Error when its clock decision publishes /clock beside that server,
            // and a Log line "ros sink: created ..."; and its constructor hooks world initialization (game
            // and PIE worlds). No node, no threads: the node comes with the first publish. No non-creating
            // lookup gives an address, so an audit — asked for every row with a driven sensor host whose
            // recorder or controller lists the sink — may create it.
            const FSensorSinkPtr Sink = FSensorSinkRegistry::Get().Find(SinkName);
            if (Sink.IsValid() && !Sink->GetExportNameAddress(HostName, Sensor->GetSensorName()).IsEmpty())
            {
                // As FRsNameLedger::Note names a sink's namespace, and FRsNameSinkSpelling spells the host.
                Add(FString::Printf(TEXT("sink|%s"), *SinkName.ToString().ToLower()),
                    Sink->GetExportNameAddress(HostName, FRsNameRegistry::HostSpellingProbeSensor()));
            }
        }
    }
}

FRsWorldSensors FRsWorldSensors::Gather(const TArray<AActor*>& WorldActors)
{
    FRsWorldSensors Out;
    for (const AActor* Actor : WorldActors)
    {
        if (!IsValid(Actor))
        {
            continue;
        }
        for (const UActorComponent* Component : Actor->GetComponents())
        {
            if (const USemanticSegmentationSensor* Seg = Cast<USemanticSegmentationSensor>(Component))
            {
                Out.Segmentation.Add(Seg);
            }
            else if (const UThermalSensor* Thermal = Cast<UThermalSensor>(Component))
            {
                Out.Thermal.Add(Thermal);
            }
        }
    }
    return Out;
}

bool FRsNameRegistry::MightWrite(ERsNameWriter Writer, const AActor* Actor, const FRsWorldSensors& Sensors)
{
    if (!Actor)
    {
        return false;
    }
    // One case per writer: every route by which a name can reach that writer's output.
    // Test: RealisticSensors.Names.Predict.EachWriter.
    switch (Writer)
    {
    case ERsNameWriter::SensorHost:
        // A sensor's host folder, any mode: a Manual sensor's records carry its host's name too.
        return HostsASensor(Actor);
    case ERsNameWriter::TrackedActor:
        // TrackedActors `name`: the recorder's own test for the tag.
        return USensorWorldSubsystem::IsTrackTagged(Actor);
    case ERsNameWriter::PropertyTracker:
        // A tracker excluded from capture writes no key of `properties`, but the flag can change at
        // play: the scope lists it.
        return Actor->IsA<APropertyTrackerActor>();
    case ERsNameWriter::SegmentationInstance:
        // instance_map `actor_name`, by the one route a segmentation sensor registers an actor: a tag of the world's
        // label prefix (RS ADR-0051). Asked of the actor ALONE, whatever sensors the level holds: sensors are often
        // spawned or attached at play (owner, 2026-10-14).
        return CarriesLabelTag(Actor, WorldLabelPrefix(Actor));
    case ERsNameWriter::ThermalStencil:
        // sensor_config.json `stencil_allocations[].actor_name`: what a thermal sensor in Stencil mode
        // — the CLASS DEFAULT source mode — allocates a stencil for with the DEFAULT prefix, asked of
        // the actor alone (owner's decision 2026-10-14), or a Stencil-mode sensor of the level by its
        // own prefix (written config or not: its settings can change at play).
        return CarriesThermalTagOnAMesh(Actor, DefaultThermalTagPrefix()) || AnyThermalAllocatesStencilFor(Actor, Sensors);
    default:
        return false;
    }
}

bool FRsNameRegistry::WillWrite(ERsNameWriter Writer, const AActor* Actor, const FRsWorldSensors& Sensors)
{
    if (!Actor)
    {
        return false;
    }
    // Only what a writer the level holds does with its own settings — and a sensor writes only when
    // it is driven (IsDriven). So for the sensor writers WillWrite holds exactly when
    // PredictNamespaces gives a namespace. Tests: RealisticSensors.Names.Predict.EachWriter, .AuditScopeIsMightWrite.
    switch (Writer)
    {
    case ERsNameWriter::SensorHost:
        for (const UActorComponent* Component : Actor->GetComponents())
        {
            if (IsSensorComponent(Component) && IsDriven(Component))
            {
                return true;
            }
        }
        return false;
    case ERsNameWriter::TrackedActor:
        // NOTE: the recorder's bExportActorMetadata (RecorderOf): in an editor world the class
        // default — the audit runs before a world session exists, so a recorder that turns it off at
        // play is not seen; in a game world the world's own recorder.
        return USensorWorldSubsystem::IsTrackTagged(Actor) && RecorderOf(Actor)->bExportActorMetadata;
    case ERsNameWriter::PropertyTracker:
    {
        // A tracker's name is a key of TrackedActors `properties`: written only while the recorder
        // writes that file (bExportActorMetadata, read as for TrackedActor above) — the session start
        // and a late tracker alike (USensorWorldSubsystem::StartRecording, RegisterPropertyTracker).
        // Never a tracker under the plugin's own key `rs`: the session refuses it before its name is
        // recorded (USensorWorldSubsystem::IsReservedPropertiesKey, the refusal's own test; RS ADR-0047
        // decision 2), so two such trackers are no clash. The silent name read: a prediction spends no
        // bad-tag Error. Tests: RealisticSensors.Names.Predict.GameWorldReadsTheLiveRecorder,
        // .ReservedTrackerNameIsNotWritten.
        const APropertyTrackerActor* Tracker = Cast<APropertyTrackerActor>(Actor);
        bool bHasRsName = false;
        return Tracker && !Tracker->bExcludeFromCapture && RecorderOf(Actor)->bExportActorMetadata
            && !USensorWorldSubsystem::IsReservedPropertiesKey(FRsActorNames::GetRsName(Tracker, bHasRsName));
    }
    case ERsNameWriter::SegmentationInstance:
        for (const USemanticSegmentationSensor* Seg : Sensors.Segmentation)
        {
            if (WritesInstanceFor(Seg, Actor) && IsDriven(Seg))
            {
                return true;
            }
        }
        return false;
    case ERsNameWriter::ThermalStencil:
        for (const UThermalSensor* Thermal : Sensors.Thermal)
        {
            if (WritesStencilAllocationFor(Thermal, Actor) && IsDriven(Thermal))
            {
                return true;
            }
        }
        return false;
    default:
        return false;
    }
}

bool FRsNameRegistry::MightAnyWrite(const AActor* Actor, const FRsWorldSensors& Sensors)
{
    for (int32 i = 0; i < static_cast<int32>(ERsNameWriter::Count); ++i)
    {
        if (MightWrite(static_cast<ERsNameWriter>(i), Actor, Sensors))
        {
            return true;
        }
    }
    return false;
}

bool FRsNameRegistry::WillAnyWrite(const AActor* Actor, const FRsWorldSensors& Sensors)
{
    for (int32 i = 0; i < static_cast<int32>(ERsNameWriter::Count); ++i)
    {
        if (WillWrite(static_cast<ERsNameWriter>(i), Actor, Sensors))
        {
            return true;
        }
    }
    return false;
}

void FRsNameRegistry::PredictNamespaces(ERsNameWriter Writer, const AActor* Actor, const FRsWorldSensors& Sensors,
    TArray<FRsPredictedNamespace>& Out)
{
    Out.Reset();
    if (!WillWrite(Writer, Actor, Sensors))
    {
        return;
    }
    switch (Writer)
    {
    case ERsNameWriter::SensorHost:
        for (const UActorComponent* Component : Actor->GetComponents())
        {
            if (IsSensorComponent(Component))
            {
                AddSensorNamespaces(Component, Actor, /*bWithSinks*/ true, Out);
            }
        }
        break;
    case ERsNameWriter::SegmentationInstance:
        for (const USemanticSegmentationSensor* Seg : Sensors.Segmentation)
        {
            if (WritesInstanceFor(Seg, Actor))
            {
                AddSensorNamespaces(Seg, Seg->GetOwner(), /*bWithSinks*/ false, Out);
            }
        }
        break;
    case ERsNameWriter::ThermalStencil:
        for (const UThermalSensor* Thermal : Sensors.Thermal)
        {
            if (WritesStencilAllocationFor(Thermal, Actor))
            {
                AddSensorNamespaces(Thermal, Thermal->GetOwner(), /*bWithSinks*/ false, Out);
            }
        }
        break;
    default:
        // RS_Track and a property tracker: the world session's TrackedActors.
        Out.Add({ WorldSessionNamespace(), FString() });
        break;
    }
    Out.Sort([](const FRsPredictedNamespace& A, const FRsPredictedNamespace& B) { return A.Namespace < B.Namespace; });
}

void FRsNameRegistry::PredictNamespaces(const AActor* Actor, const FRsWorldSensors& Sensors, TArray<FString>& Out)
{
    Out.Reset();
    TArray<FRsPredictedNamespace> OfWriter;
    for (int32 i = 0; i < static_cast<int32>(ERsNameWriter::Count); ++i)
    {
        PredictNamespaces(static_cast<ERsNameWriter>(i), Actor, Sensors, OfWriter);
        for (FRsPredictedNamespace& Predicted : OfWriter)
        {
            Out.AddUnique(MoveTemp(Predicted.Namespace));
        }
    }
    Out.Sort();
}
