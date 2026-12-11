#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorInterface.h"
#include "Core/SensorExportUtils.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "GameFramework/Actor.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "Misc/Paths.h"
#include "UObject/UnrealType.h"
#include "Core/LogCategories.h"

// ============================================================================
// Registration
// ============================================================================

void FSensorInterfaceUtils::RegisterSensorWithControllers(USceneComponent* SensorComponent)
{
    if (!SensorComponent)
    {
        return;
    }

    ISensorInterface* Sensor = Cast<ISensorInterface>(SensorComponent);
    if (!Sensor)
    {
        return;
    }

    FSensorCommonSettings& Settings = Sensor->GetCommonSettings();
    ESensorControlMode Mode = Settings.ControlMode;

    // Build script interface for registration
    TScriptInterface<ISensorInterface> Interface;
    Interface.SetObject(SensorComponent);
    Interface.SetInterface(Sensor);

    // The ONE way into the world's sensor list (USensorWorldSubsystem::JoinWorldSensors), for EVERY
    // mode, Manual included: lifecycle events (late spawns, tag mutations, destroyed actors) reach
    // every sensor — ERescanPolicy is the opt-out, not who drives the captures. Then its owner,
    // whose RegisterSensor does not touch that list. (testbed 2.1c D1.)
    // Test: RealisticSensors.Lifecycle.Dispatch.WorldSensorExactlyOnce.
    if (UWorld* World = SensorComponent->GetWorld())
    {
        if (USensorWorldSubsystem* WorldSub = World->GetSubsystem<USensorWorldSubsystem>())
        {
            WorldSub->JoinWorldSensors(Interface);
        }
    }

    if (Mode == ESensorControlMode::Manual)
    {
        return;
    }

    // Group → register with SensorController
    if (Mode == ESensorControlMode::Group)
    {
        if (USensorController* Ctrl = GetTargetController(Settings, SensorComponent->GetOwner()))
        {
            Ctrl->RegisterSensor(Interface);
        }
    }

    // World → register with WorldSubsystem
    if (Mode == ESensorControlMode::World)
    {
        if (UWorld* World = SensorComponent->GetWorld())
        {
            if (USensorWorldSubsystem* WorldSub = World->GetSubsystem<USensorWorldSubsystem>())
            {
                WorldSub->RegisterSensor(Interface);
            }
        }
    }

    UE_LOG(LogRealisticSensors, Verbose,
        TEXT("SensorInterfaceUtils: Registered '%s' with mode %s"),
        *Sensor->GetSensorName(), *UEnum::GetValueAsString(Mode));
}

void FSensorInterfaceUtils::UnregisterSensorFromControllers(USceneComponent* SensorComponent)
{
    if (!SensorComponent)
    {
        return;
    }

    ISensorInterface* Sensor = Cast<ISensorInterface>(SensorComponent);
    if (!Sensor)
    {
        return;
    }

    // Build script interface for unregistration
    TScriptInterface<ISensorInterface> Interface;
    Interface.SetObject(SensorComponent);
    Interface.SetInterface(Sensor);

    // Unregister from SensorController (unconditionally - safe if not registered)
    FSensorCommonSettings& Settings = Sensor->GetCommonSettings();
    if (USensorController* Ctrl = GetTargetController(Settings, SensorComponent->GetOwner()))
    {
        Ctrl->UnregisterSensor(Interface);
    }

    // Leave the world's sensor list (the mirror of RegisterSensorWithControllers), and the world
    // recorder (unconditionally - safe if not registered).
    if (UWorld* World = SensorComponent->GetWorld())
    {
        if (USensorWorldSubsystem* WorldSub = World->GetSubsystem<USensorWorldSubsystem>())
        {
            WorldSub->LeaveWorldSensors(Interface);
            WorldSub->UnregisterSensor(Interface);
        }
    }

    UE_LOG(LogRealisticSensors, Verbose,
        TEXT("SensorInterfaceUtils: Unregistered '%s'"),
        *Sensor->GetSensorName());
}

/** The component's owning actor, for GetTargetController (null for a sensor that is not a component). */
static AActor* OwningActorOf(const UObject* SensorObject)
{
    const UActorComponent* Component = Cast<UActorComponent>(SensorObject);
    return Component ? Component->GetOwner() : nullptr;
}

FSensorModeOwner FSensorInterfaceUtils::FindOwnerByMode(const UObject* SensorObject)
{
    FSensorModeOwner Owner;
    ISensorInterface* Sensor = Cast<ISensorInterface>(const_cast<UObject*>(SensorObject));
    if (!Sensor)
    {
        return Owner;
    }
    const FSensorCommonSettings& Settings = Sensor->GetCommonSettings();
    const ESensorControlMode Mode = Settings.ControlMode;

    // World: the world subsystem when the world has one.
    if (Mode == ESensorControlMode::World)
    {
        const UWorld* World = SensorObject->GetWorld();
        Owner.World = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    }
    // Group: the sensor's target controller.
    else if (Mode == ESensorControlMode::Group)
    {
        Owner.Controller = GetTargetController(Settings, OwningActorOf(SensorObject));
    }
    return Owner;
}

/** FindCaptureDriver's rule, as the owner object: at most one of the two is set. */
static FSensorModeOwner FindDrivingOwner(const UObject* SensorObject)
{
    USensorController* Controller = nullptr;
    USensorWorldSubsystem* WorldSub = nullptr;

    if (ISensorInterface* Sensor = Cast<ISensorInterface>(const_cast<UObject*>(SensorObject)))
    {
        // 1. The driver whose running session holds the sensor: its target controller's, then the
        // world subsystem's. The recorded set, not the mode: detach_sensor sets Manual before the
        // sensor closes its session, and a mode can be written directly.
        USensorController* Target = FSensorInterfaceUtils::GetTargetController(Sensor->GetCommonSettings(), OwningActorOf(SensorObject));
        const UWorld* World = SensorObject->GetWorld();
        USensorWorldSubsystem* Sub = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
        if (Target && Target->GetCaptureDriver().HoldsInRunningSession(SensorObject))
        {
            Controller = Target;
        }
        else if (Sub && Sub->GetCaptureDriver().HoldsInRunningSession(SensorObject))
        {
            WorldSub = Sub;
        }
        else
        {
            // 2. No session holds it: the owner its mode names.
            const FSensorModeOwner ByMode = FSensorInterfaceUtils::FindOwnerByMode(SensorObject);
            Controller = ByMode.Controller;
            WorldSub = ByMode.World;
        }
    }

    FSensorModeOwner Owner;
    Owner.Controller = Controller;
    Owner.World = WorldSub;
    return Owner;
}

const FSensorCaptureDriver* FSensorInterfaceUtils::FindCaptureDriver(const UObject* SensorObject,
    const ISensorCaptureDriverOwner** OutOwner)
{
    const FSensorModeOwner Owner = FindDrivingOwner(SensorObject);
    if (OutOwner)
    {
        *OutOwner = Owner.Controller ? static_cast<const ISensorCaptureDriverOwner*>(Owner.Controller)
                  : Owner.World      ? static_cast<const ISensorCaptureDriverOwner*>(Owner.World)
                                     : nullptr;
    }
    return Owner.Controller ? &Owner.Controller->GetCaptureDriver()
         : Owner.World      ? &Owner.World->GetCaptureDriver()
                            : nullptr;
}

void FSensorInterfaceUtils::LeaveRunningSession(UObject* SensorObject)
{
    ISensorInterface* Sensor = Cast<ISensorInterface>(SensorObject);
    if (!Sensor)
    {
        return;
    }
    TScriptInterface<ISensorInterface> Interface;
    Interface.SetObject(SensorObject);
    Interface.SetInterface(Sensor);

    // The driver whose running session HOLDS it (rule 1), whatever its mode says by now: a sensor
    // detached mid-session already says Manual. Not the mode's owner (rule 2): that one has no
    // session to close for it.
    const FSensorModeOwner Owner = FindDrivingOwner(SensorObject);
    if (Owner.Controller && Owner.Controller->GetCaptureDriver().HoldsInRunningSession(SensorObject))
    {
        Owner.Controller->LeaveSession(Interface);
    }
    else if (Owner.World && Owner.World->GetCaptureDriver().HoldsInRunningSession(SensorObject))
    {
        Owner.World->LeaveSession(Interface);
    }
}

FString FSensorInterfaceUtils::GetLandscapeGrassRecord(const USceneComponent* SensorComponent)
{
    const UWorld* World = SensorComponent ? SensorComponent->GetWorld() : nullptr;
    const USensorWorldSubsystem* WS = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        return TEXT("none");
    }
    const bool bWorldSensor = FindCaptureDriver(SensorComponent) == &WS->GetCaptureDriver();
    return WS->GetLandscapeGrassRecordFor(bWorldSensor);
}

bool FSensorInterfaceUtils::IsInRunningSession(USceneComponent* SensorComponent, FString& OutWhat)
{
    // The driver whose running session HOLDS the sensor (FindCaptureDriver's rule 1), whatever its
    // mode says by now. A member the session does not hold — one that left it (shut down under it,
    // or registered again), one refused for its folder, one it never took in — is recorded by nothing.
    // Tests: RealisticSensors.Controller.Driver.LeftMemberMayChangeMode,
    // RealisticSensors.WorldSubsystem.Takeover.ControlModeChangeRefusedWhileRecording.
    const FSensorModeOwner Owner = FindDrivingOwner(SensorComponent);

    if (Owner.World && Owner.World->GetCaptureDriver().HoldsInRunningSession(SensorComponent))
    {
        OutWhat = TEXT("a world recording session");
        return true;
    }
    if (Owner.Controller && Owner.Controller->GetCaptureDriver().HoldsInRunningSession(SensorComponent))
    {
        OutWhat = FString::Printf(TEXT("controller '%s'"), *Owner.Controller->GetName());
        return true;
    }
    return false;
}

ESessionFixedChange FSensorInterfaceUtils::ChangeSessionFixedField(USceneComponent* SensorComponent,
    TConstArrayView<FSessionFixedValue> Values, TFunctionRef<void()> Write, FString& OutError)
{
    ISensorInterface* Sensor = Cast<ISensorInterface>(SensorComponent);
    if (!Sensor)
    {
        Write();
        return ESessionFixedChange::Applied;
    }

    // A value outside the field's range is refused before anything else: a render target of size 0
    // (or a negative one) is a fatal engine check at the next InitializeSensor, which for a Manual
    // sensor is this call. Test: RealisticSensors.SessionFixed.OutOfRangeRefused.
    TArray<FString> Fields;
    for (const FSessionFixedValue& V : Values)
    {
        const TOptional<FInt32Interval> Range = Sensor->GetSessionFixedRange(V.Property);
        const FString Field = V.Property ? V.Property->GetName() : FString(TEXT("?"));
        if (Range.IsSet() && (V.Value < Range->Min || V.Value > Range->Max))
        {
            OutError = FString::Printf(TEXT("'%s' must be in [%d, %d], got %lld: '%s' unchanged; nothing was applied"),
                *Field, Range->Min, Range->Max, V.Value, *Sensor->GetSensorName());
            UE_LOG(LogRealisticSensors, Error, TEXT("%s"), *OutError);
            return ESessionFixedChange::OutOfRange;
        }
        Fields.AddUnique(Field);
    }
    const FString FieldText = FString::Join(Fields, TEXT("/"));

    FString RecordedBy;
    if (IsInRunningSession(SensorComponent, RecordedBy))
    {
        OutError = FString::Printf(
            TEXT("'%s' is fixed for a session: '%s' is recorded by %s -- change it between sessions; nothing was applied"),
            *FieldText, *Sensor->GetSensorName(), *RecordedBy);
        UE_LOG(LogRealisticSensors, Error, TEXT("%s"), *OutError);
        return ESessionFixedChange::InRunningSession;
    }

    if (!Sensor->IsInitialized())
    {
        Write();
        return ESessionFixedChange::Applied;
    }

    // NOTE: only a MANUAL sensor is initialized again here. InitializeSensor writes
    // sensor_config.json (and segmentation's instance_map.json) to the sensor's OutputPath, which
    // between sessions is still the CLOSED session's folder for any sensor a session took in: that
    // session's config would then state the new resolution over frames captured at the old one, with
    // init-time session_stats over its final ones. So a sensor in any other mode — driven, or one
    // whose owner no longer lists it (unregistered, its controller gone) — is only shut down; the next
    // session that drives it initializes it, after giving it that session's folder
    // (FSensorCaptureDriver::BeginSession / AddSensor). A Manual sensor's folder is its caller's, and
    // nothing else would initialize it: it is rebuilt in place.
    // Tests: RealisticSensors.SessionFixed.BetweenSessionsRebuildsAtNextSession,
    // .UnregisteredDrivenSensorNotReinitialized, .ManualReinitializedInPlace.
    const bool bInPlace = Sensor->GetCommonSettings().ControlMode == ESensorControlMode::Manual;
    Sensor->ShutdownSensor();
    Write();
    if (bInPlace)
    {
        Sensor->InitializeSensor();
    }
    UE_LOG(LogRealisticSensors, Log, TEXT("'%s': '%s' changed between sessions: %s"),
        *Sensor->GetSensorName(), *FieldText,
        bInPlace ? TEXT("Manual, initialized again in place")
                 : TEXT("shut down; the next session that drives it initializes it"));
    return ESessionFixedChange::Applied;
}

TArray<const FProperty*> FSensorInterfaceUtils::GetPresetOwnedProperties(const UObject* SensorObject, const UObject* Preset)
{
    TArray<const FProperty*> Owned;
    const ISensorInterface* Sensor = Cast<ISensorInterface>(SensorObject);
    if (!Sensor || !Preset)
    {
        return Owned;
    }
    for (const FString& Path : Sensor->GetPresetOwnedPathsFor(Preset))
    {
        TArray<FString> Segments;
        Path.ParseIntoArray(Segments, TEXT("."), /*CullEmpty*/ true);
        const UStruct* Struct = SensorObject->GetClass();
        const FProperty* Leaf = nullptr;
        for (int32 i = 0; i < Segments.Num() && Struct; ++i)
        {
            Leaf = Struct->FindPropertyByName(FName(*Segments[i]));
            const FStructProperty* AsStruct = CastField<FStructProperty>(Leaf);
            Struct = (i < Segments.Num() - 1) ? (AsStruct ? AsStruct->Struct.Get() : nullptr) : Struct;
        }
        if (Leaf && Struct)
        {
            Owned.Add(Leaf);
        }
        else
        {
            UE_LOG(LogRealisticSensors, Error, TEXT("'%s': the preset-owned path '%s' names no property (a typo in the sensor's list)"),
                *Sensor->GetSensorName(), *Path);
        }
    }
    return Owned;
}

UObject* FSensorInterfaceUtils::GetAssignedPreset(const UObject* SensorObject)
{
    const ISensorInterface* Sensor = Cast<ISensorInterface>(SensorObject);
    const FObjectPropertyBase* PresetProperty = Sensor ? Sensor->GetPresetProperty() : nullptr;
    return PresetProperty ? PresetProperty->GetObjectPropertyValue_InContainer(SensorObject) : nullptr;
}

#if WITH_EDITOR
void FSessionFixedEditorEdit::Begin(const USceneComponent* SensorComponent, const FProperty* PropertyAboutToChange)
{
    Property = nullptr;
    const ISensorInterface* Sensor = Cast<ISensorInterface>(SensorComponent);
    const FNumericProperty* Numeric = CastField<FNumericProperty>(PropertyAboutToChange);
    if (Sensor && Numeric && Numeric->IsInteger() && Sensor->GetSessionFixedRange(Numeric).IsSet())
    {
        Property = Numeric;
        ValueBefore = Numeric->GetSignedIntPropertyValue(Numeric->ContainerPtrToValuePtr<void>(SensorComponent));
    }
}

ESessionFixedChange FSessionFixedEditorEdit::End(USceneComponent* SensorComponent, const FProperty* MemberProperty)
{
    const FProperty* Remembered = Property;
    Property = nullptr;
    const ISensorInterface* Sensor = Cast<ISensorInterface>(SensorComponent);
    const FNumericProperty* Edited = CastField<FNumericProperty>(MemberProperty);
    if (!Sensor || !Edited || !Edited->IsInteger() || !Sensor->GetSessionFixedRange(Edited).IsSet())
    {
        return ESessionFixedChange::Applied;
    }

    // The editor has written the field already: the one path does the rest.
    void* ValuePtr = Edited->ContainerPtrToValuePtr<void>(SensorComponent);
    const FSessionFixedValue Value{ Edited, Edited->GetSignedIntPropertyValue(ValuePtr) };
    FString Refused;
    const ESessionFixedChange Change = FSensorInterfaceUtils::ChangeSessionFixedField(SensorComponent, MakeArrayView(&Value, 1), [] {}, Refused);
    if (Change != ESessionFixedChange::Applied)
    {
        if (Remembered == Edited)
        {
            Edited->SetIntPropertyValue(ValuePtr, ValueBefore);
        }
        else
        {
            // An edit with no PreEditChange before it (a caller that sent PostEditChange alone): the value
            // it replaced is unknown, so it cannot be put back.
            UE_LOG(LogRealisticSensors, Error, TEXT("'%s': the refused '%s' could not be put back (no PreEditChange came before the edit)"),
                *Sensor->GetSensorName(), *Edited->GetName());
        }
    }
    return Change;
}
#endif

USensorController* FSensorInterfaceUtils::GetTargetController(const FSensorCommonSettings& Settings, AActor* OwningActor)
{
    // Explicit target takes priority
    if (USensorController* Target = Settings.TargetController.Get())
    {
        return Target;
    }

    // Default: owner's controller
    if (OwningActor)
    {
        return OwningActor->FindComponentByClass<USensorController>();
    }

    return nullptr;
}

// ============================================================================
// Path Building
// ============================================================================

namespace
{
    /** SetRelativeRootOverrideForTest's root; empty = ProjectSavedDir(). */
    FString GRelativeRootOverrideForTest;
}

void FSensorInterfaceUtils::SetRelativeRootOverrideForTest(const FString& Root)
{
    check(IsInGameThread());
    GRelativeRootOverrideForTest = Root;
}

namespace
{
    /** AdvanceRetryClockForTest's offset; only grows (see the NOTE at the declaration). */
    double GRetryClockOffsetForTest_s = 0.0;
}

double RS::RetryNowSeconds()
{
    return FPlatformTime::Seconds() + GRetryClockOffsetForTest_s;
}

void RS::AdvanceRetryClockForTest(double Seconds)
{
    check(IsInGameThread());
    check(Seconds > 0.0);
    GRetryClockOffsetForTest_s += Seconds;
}

FString FSensorInterfaceUtils::ResolveOutputPath(const FString& RawPath)
{
    const FString RelativeRoot = GRelativeRootOverrideForTest.IsEmpty()
        ? FPaths::ProjectSavedDir() : GRelativeRootOverrideForTest;
    if (RawPath.IsEmpty())
    {
        return FPaths::ConvertRelativePathToFull(RelativeRoot);
    }

    if (!FPaths::IsRelative(RawPath))
    {
        FString Result = RawPath;
        FPaths::NormalizeDirectoryName(Result);
        return Result;
    }

    FString Result = FPaths::Combine(RelativeRoot, RawPath);
    FPaths::CollapseRelativeDirectories(Result);
    FPaths::NormalizeDirectoryName(Result);
    return FPaths::ConvertRelativePathToFull(Result);
}

UObject* FSensorInterfaceUtils::FindExportPathHolder(
    const TArray<TScriptInterface<ISensorInterface>>& Sensors, const UObject* SensorObj, const FString& Path,
    const TCHAR* Owner, TFunctionRef<bool(const UObject*)> HoldsFolder)
{
    // A host folder is its RS_Name or its full FName and a sensor folder its full component name,
    // so two sensors meet here only when two hosts carry the same
    // RS_Name value or share an FName across sublevels. Both would write one tree and overwrite
    // each other, so the second is refused (the owner's rule: folders never collide) — loudly,
    // naming both.
    for (const TScriptInterface<ISensorInterface>& Other : Sensors)
    {
        UObject* OtherObj = Other.GetObject();
        if (Other && OtherObj != SensorObj && HoldsFolder(OtherObj) && Other->GetCommonSettings().OutputPath == Path)
        {
            UE_LOG(LogRealisticSensors, Error,
                TEXT("%s: '%s' is REFUSED for this session (not recorded): its folder %s is already '%s''s — "
                     "two hosts share an RS_Name value or an FName; give one a unique RS_Name tag. Names are read "
                     "when a session begins and when a sensor registers with its owner: a tag changed now does "
                     "nothing for the running session — start a new one, or unregister and register this sensor"),
                Owner, *GetPathNameSafe(SensorObj), *Path, *GetPathNameSafe(OtherObj));
            return OtherObj;
        }
    }
    return nullptr;
}

AActor* FSensorInterfaceUtils::GetSensorHostActor(const UObject* SensorObj)
{
    const UActorComponent* Component = Cast<UActorComponent>(SensorObj);
    return Component ? Component->GetOwner() : nullptr;
}

FString FSensorInterfaceUtils::BuildSensorExportPath(
    const FString& BasePath,
    const FString& HostName,
    const FString& SensorName)
{
    FString FinalPath = BasePath;

    // Add the host's name (none for a sensor with no host)
    if (!HostName.IsEmpty())
    {
        FinalPath = FPaths::Combine(FinalPath, HostName);
    }

    // Add sensor name
    FinalPath = FPaths::Combine(FinalPath, SensorName);

    return FinalPath;
}
