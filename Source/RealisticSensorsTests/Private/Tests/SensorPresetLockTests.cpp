// SensorPresetLockTests.cpp — a preset locks the fields it owns (testbed 2.1d T5, Part E).
//
// A DVS or LiDAR sensor with a hardware preset assigned stamps the preset's values into the
// fields it owns at InitializeSensor. An editor edit, an attach_sensor value or a configure_sensor
// value for one of them was overwritten at the next init, without a warning, while the reply
// counted it as applied. Now the fields the preset owns (GetPresetOwnedPaths, the same list the
// stamp writes) cannot be changed while it is assigned:
//
//   DVSRpcRefused        configure_sensor naming a field the ASSIGNED preset owns is refused whole,
//                        -32012 with data {reason: "preset_owned", field, fields, preset}: no key of
//                        the call is written, and the preset's value is the one in force after init.
//                        ImageWidth is preset-owned AND session-fixed: mid-session it is the preset
//                        refusal (-32012), not the session-fixed one (-32011).
//   LiDARRpcRefused      attach_sensor whose config sets SensorPreset AND a field that preset owns
//                        is refused (the preset of the call counts, not only an assigned one), and
//                        nothing is attached.
//   ClearThenSet         on a LiDAR with a preset, a configure_sensor naming an owned field alone is
//                        refused; one that clears SensorPreset in the same call applies, and the
//                        value set holds through init.
//   OwnedPaths           each sensor's GetPresetOwnedPaths() is exactly the list its stamp writes (DVS
//                        FOVAngle only with a focal length; the optics' sensor width), empty without a
//                        preset, and every path resolves to a property.
//   CanEditChange        the editor shows an owned field read-only while the preset is assigned, an
//                        unowned one editable, and the owned one editable again once it is cleared.
//   EditorStampOnAssignment
//                        assigning a preset in the editor stamps it at once; a DVS preset of another
//                        raster, assigned while a session records the sensor, is refused by the
//                        session-fixed path and the assignment put back.
//   StageBakeRefuses     the stage.json bake (rs_property_paths.apply_properties, editor Python) refuses
//                        an owned key, a struct dict's owned member and a snake_case spelling, applies
//                        the rest, and applies an owned key whose SensorPreset the same dict clears.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.PresetLock;Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "CameraSensors/DVS/DVSSensorPreset.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "LiDARSensors/LiDARSensor.h"
#include "LiDARSensors/LiDARSensorPreset.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** Relative to ProjectSavedDir (a controller's OutputPath). */
    const TCHAR* OutputRoot = TEXT("RealisticSensorsTests/PresetLock");

    FString OutputDir(const TCHAR* Leaf)
    {
        return FSensorInterfaceUtils::ResolveOutputPath(FString(OutputRoot) / Leaf);
    }

    void DeleteOutputDir(const TCHAR* Leaf)
    {
        IFileManager::Get().DeleteDirectory(*OutputDir(Leaf), /*RequireExists*/ false, /*Tree*/ true);
    }

    FString SensorId(const UActorComponent* Comp)
    {
        return FString::Printf(TEXT("%s::%s"), *Comp->GetOwner()->GetName(), *Comp->GetName());
    }

    /** A preset in the transient package, so a config names it by a path StaticLoadObject finds. */
    template <typename TPreset>
    TPreset* NewPreset(const TCHAR* Name)
    {
        return NewObject<TPreset>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), TPreset::StaticClass(), FName(Name)));
    }

    /** A Group DVS on the fixture's host that renders nothing but its config (CPU: no GPU under -nullrhi). */
    UDVSSensor* AddDvs(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name, UDVSSensorPreset* Preset)
    {
        UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor, FName(Name));
        Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        Dvs->GetCommonSettings().bExportFrameMetadata = false;
        Dvs->Outputs.Reset();
        Dvs->bEnableVisualizationRT = false;
        Dvs->Config.bEnableDiagnosticLog = false;
        Dvs->Config.ProcessingMode = EDVSProcessingMode::CPU;
        Dvs->SensorPreset = Preset;
        Fx.HostActor->AddInstanceComponent(Dvs);
        Dvs->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Dvs));
        return Dvs;
    }

    ULiDARSensor* AddLidar(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name, ULiDARSensorPreset* Preset)
    {
        ULiDARSensor* Lidar = NewObject<ULiDARSensor>(Fx.HostActor, FName(Name));
        Lidar->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        Lidar->GetCommonSettings().bExportFrameMetadata = false;
        Lidar->Outputs.Reset();
        Lidar->bShowScanPreview = false;
        Lidar->SensorPreset = Preset;
        Fx.HostActor->AddInstanceComponent(Lidar);
        Lidar->RegisterComponent();
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Lidar));
        return Lidar;
    }

    /** data.fields of a refusal, joined with ",". */
    FString DataFields(const RealisticSensorsTests::FRpcReply& R)
    {
        TArray<FString> Fields;
        if (const TSharedPtr<FJsonObject> Data = R.ErrorData())
        {
            Data->TryGetStringArrayField(TEXT("fields"), Fields);
        }
        return FString::Join(Fields, TEXT(","));
    }

    /** One editor edit as the Details panel and set_editor_property make it: PreEditChange, the write,
     *  PostEditChangeProperty. */
    void EditorEdit(UObject* Obj, FProperty* Prop, TFunctionRef<void()> Write)
    {
        Obj->PreEditChange(Prop);
        Write();
        FPropertyChangedEvent Event(Prop, EPropertyChangeType::ValueSet);
        Obj->PostEditChangeProperty(Event);
    }

    bool HasComponentNamed(const AActor* Actor, const TCHAR* Name)
    {
        for (const UActorComponent* C : Actor->GetComponents())
        {
            if (IsValid(C) && C->GetName() == Name) { return true; }
        }
        return false;
    }
}

// ----------------------------------------------------------------------------
// DVS: configure_sensor naming a field the assigned preset owns is refused whole
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPresetLockDVSRpcRefusedTest,
    "RealisticSensors.PresetLock.DVSRpcRefused", TestFlags)

bool FRSPresetLockDVSRpcRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    DeleteOutputDir(TEXT("DVS"));
    Fx.Controller->OutputPath = OutputDir(TEXT("DVS"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;

    UDVSSensorPreset* Preset = NewPreset<UDVSSensorPreset_DAVIS346>(TEXT("DA_Test_DAVIS346"));
    UDVSSensor* Dvs = AddDvs(Fx, TEXT("DvsLocked"), Preset);
    const float LogEpsilonBefore = Dvs->Config.LogEpsilon;
    if (!TestTrue(TEXT("precondition: the call's values differ from the preset's and the sensor's"),
            !FMath::IsNearlyEqual(Preset->PositiveThreshold, 0.9f) && !FMath::IsNearlyEqual(LogEpsilonBefore, 0.005f)))
    {
        return false;
    }

    // An owned key beside one the preset does not own: the call is refused whole.
    const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc":"2.0","id":1,"method":"configure_sensor","params":{"sensor_id":"%s","config":{"Config.LogEpsilon":0.005,"Config.PositiveThreshold":0.9}}})"),
        *SensorId(Dvs)));
    TestEqual(TEXT("refused with RsErr_PresetOwned"), R.ErrorCode(), -32012);
    TestEqual(TEXT("data.reason"), R.ErrorDataString(TEXT("reason")), FString(TEXT("preset_owned")));
    TestEqual(TEXT("data.field: the owned key's path in params"), R.ErrorDataString(TEXT("field")), FString(TEXT("config.Config.PositiveThreshold")));
    TestEqual(TEXT("data.fields: every owned key of the call"), DataFields(R), FString(TEXT("config.Config.PositiveThreshold")));
    TestEqual(TEXT("data.preset: the preset that owns it, by the path a config names it with"), R.ErrorDataString(TEXT("preset")), Preset->GetPathName());
    TestEqual(TEXT("the key the preset does not own was not written either"), Dvs->Config.LogEpsilon, LogEpsilonBefore);

    Fx.Controller->StartCapturing();          // initializes the sensor: the preset is stamped
    if (!Dvs->IsInitialized())
    {
        AddError(TEXT("the DVS did not initialize under this RHI -- the mid-session half cannot run."));
        Fx.Controller->StopCapturing();
        return false;
    }
    TestEqual(TEXT("in force after init: the preset's positive threshold"), Dvs->Config.PositiveThreshold, Preset->PositiveThreshold);

    // ImageWidth is preset-owned AND session-fixed: the preset refusal comes first.
    const RealisticSensorsTests::FRpcReply Mid = RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc":"2.0","id":2,"method":"configure_sensor","params":{"sensor_id":"%s","config":{"ImageWidth":100}}})"),
        *SensorId(Dvs)));
    TestEqual(TEXT("mid-session ImageWidth: the preset refusal (-32012), not the session-fixed one"), Mid.ErrorCode(), -32012);
    TestEqual(TEXT("mid-session ImageWidth: data.field"), Mid.ErrorDataString(TEXT("field")), FString(TEXT("config.ImageWidth")));
    TestEqual(TEXT("the width in force is the preset's"), Dvs->ImageWidth, Preset->ResolutionX);

    Fx.Controller->StopCapturing();
    DeleteOutputDir(TEXT("DVS"));
    return true;
}

// ----------------------------------------------------------------------------
// LiDAR: attach_sensor with a preset and a field it owns is refused, nothing attached
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPresetLockLiDARRpcRefusedTest,
    "RealisticSensors.PresetLock.LiDARRpcRefused", TestFlags)

bool FRSPresetLockLiDARRpcRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();

    // attach_sensor attaches to the host's root.
    USceneComponent* Root = NewObject<USceneComponent>(Fx.HostActor, TEXT("Root"));
    Fx.HostActor->SetRootComponent(Root);
    Root->RegisterComponent();

    ULiDARSensorPreset* Preset = NewPreset<ULiDARSensorPreset_OS1_64>(TEXT("DA_Test_OS1_64"));
    if (!TestTrue(TEXT("precondition: the call's channel count is not the preset's"), Preset->Channels != 7))
    {
        return false;
    }
    const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc":"2.0","id":1,"method":"attach_sensor","params":{"actor_id":"%s","type_name":"LiDARSensor","name":"LidarLocked","control_mode":"Manual",)")
        TEXT(R"("config":{"bShowScanPreview":false,"SensorPreset":"%s","NoiseConfig.NoiseSeed":7,"ScanConfig.Channels":7,"ScanConfig.MaxRange":5000.0}}})"),
        *Fx.HostActor->GetName(), *Preset->GetPathName()));
    TestEqual(TEXT("refused with RsErr_PresetOwned"), R.ErrorCode(), -32012);
    TestEqual(TEXT("data.reason"), R.ErrorDataString(TEXT("reason")), FString(TEXT("preset_owned")));
    TestEqual(TEXT("data.field: the first owned key of the call"), R.ErrorDataString(TEXT("field")), FString(TEXT("config.ScanConfig.Channels")));
    TestEqual(TEXT("data.fields: every owned key, in call order"), DataFields(R), FString(TEXT("config.ScanConfig.Channels,config.ScanConfig.MaxRange")));
    TestEqual(TEXT("data.preset: the call's own preset counts, though none is assigned yet"), R.ErrorDataString(TEXT("preset")), Preset->GetPathName());
    TestFalse(TEXT("nothing was attached"), HasComponentNamed(Fx.HostActor, TEXT("LidarLocked")));
    return true;
}

// ----------------------------------------------------------------------------
// Clearing the preset in the same call unlocks the field
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPresetLockClearThenSetTest,
    "RealisticSensors.PresetLock.ClearThenSet", TestFlags)

bool FRSPresetLockClearThenSetTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    DeleteOutputDir(TEXT("ClearThenSet"));
    Fx.Controller->OutputPath = OutputDir(TEXT("ClearThenSet"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;

    ULiDARSensorPreset* Preset = NewPreset<ULiDARSensorPreset_VLP32C>(TEXT("DA_Test_VLP32C"));
    ULiDARSensor* Lidar = AddLidar(Fx, TEXT("LidarClear"), Preset);
    if (!TestTrue(TEXT("precondition: 7 channels is neither the preset's nor the sensor's"), Preset->Channels != 7 && Lidar->ScanConfig.Channels != 7))
    {
        return false;
    }

    // The owned field alone, with the preset still assigned: refused.
    const RealisticSensorsTests::FRpcReply Locked = RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc":"2.0","id":1,"method":"configure_sensor","params":{"sensor_id":"%s","config":{"ScanConfig.Channels":7}}})"),
        *SensorId(Lidar)));
    TestEqual(TEXT("an owned field with the preset assigned: -32012"), Locked.ErrorCode(), -32012);
    TestEqual(TEXT("...and data.preset names the assigned preset"), Locked.ErrorDataString(TEXT("preset")), Preset->GetPathName());

    // Cleared in the same call: the field is the caller's.
    const RealisticSensorsTests::FRpcReply Cleared = RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc":"2.0","id":2,"method":"configure_sensor","params":{"sensor_id":"%s","config":{"ScanConfig.Channels":7,"SensorPreset":""}}})"),
        *SensorId(Lidar)));
    TestEqual(TEXT("clear-then-set in one call: no error"), Cleared.ErrorCode(), 0);
    TestNull(TEXT("the preset is cleared"), Lidar->SensorPreset.Get());
    TestEqual(TEXT("the field holds the call's value"), Lidar->ScanConfig.Channels, 7);

    Fx.Controller->StartCapturing();          // init: no preset to stamp
    TestTrue(TEXT("the LiDAR initialized"), Lidar->IsInitialized());
    TestEqual(TEXT("...and the value holds through init"), Lidar->ScanConfig.Channels, 7);
    Fx.Controller->StopCapturing();
    DeleteOutputDir(TEXT("ClearThenSet"));
    return true;
}

// ----------------------------------------------------------------------------
// The owned paths: exactly what the stamp writes, each a property
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPresetLockOwnedPathsTest,
    "RealisticSensors.PresetLock.OwnedPaths", TestFlags)

bool FRSPresetLockOwnedPathsTest::RunTest(const FString& Parameters)
{
    UDVSSensor* Dvs = NewObject<UDVSSensor>(GetTransientPackage());
    TestEqual(TEXT("DVS without a preset: nothing is owned"), FString::Join(Dvs->GetPresetOwnedPaths(), TEXT(",")), FString());

    Dvs->SensorPreset = NewPreset<UDVSSensorPreset_DAVIS346>(TEXT("DA_Test_Paths_DAVIS346"));
    TestTrue(TEXT("precondition: DAVIS346 carries a focal length"), Dvs->SensorPreset->ComputeFOVDegrees() > 0.0f);
    const TArray<FString> DvsPaths = Dvs->GetPresetOwnedPaths();
    TestEqual(TEXT("DVS with a focal-length preset: its raster, FOV, thresholds and the optics' sensor width"),
        FString::Join(DvsPaths, TEXT(",")),
        FString(TEXT("ImageWidth,ImageHeight,FOVAngle,Config.PositiveThreshold,Config.NegativeThreshold,Config.SigmaPositive,")
            TEXT("Config.SigmaNegative,PostProcessSettings.bOverride_DepthOfFieldSensorWidth,PostProcessSettings.DepthOfFieldSensorWidth")));
    TestEqual(TEXT("every DVS path resolves to a property"), FSensorInterfaceUtils::GetPresetOwnedProperties(Dvs, Dvs->SensorPreset).Num(), DvsPaths.Num());

    Dvs->SensorPreset = NewPreset<UDVSSensorPreset>(TEXT("DA_Test_Paths_NoFocal"));
    TestEqual(TEXT("precondition: the base preset has no focal length"), Dvs->SensorPreset->DefaultFocalLengthMm, 0.0f);
    TestFalse(TEXT("DVS with a preset without a focal length: FOVAngle is not owned (the stamp leaves it)"),
        Dvs->GetPresetOwnedPaths().Contains(TEXT("FOVAngle")));

    ULiDARSensor* Lidar = NewObject<ULiDARSensor>(GetTransientPackage());
    TestEqual(TEXT("LiDAR without a preset: nothing is owned"), FString::Join(Lidar->GetPresetOwnedPaths(), TEXT(",")), FString());
    Lidar->SensorPreset = NewPreset<ULiDARSensorPreset_VLP16>(TEXT("DA_Test_Paths_VLP16"));
    const TArray<FString> LidarPaths = Lidar->GetPresetOwnedPaths();
    TestEqual(TEXT("LiDAR: the ten ScanConfig fields"), FString::Join(LidarPaths, TEXT(",")),
        FString(TEXT("ScanConfig.ScanMode,ScanConfig.Channels,ScanConfig.UpperFOV,ScanConfig.LowerFOV,ScanConfig.HorizontalFOV,")
            TEXT("ScanConfig.RotationFrequency,ScanConfig.IntegrationPeriod,ScanConfig.PointsPerSecond,ScanConfig.MaxRange,ScanConfig.MinRange")));
    TestEqual(TEXT("every LiDAR path resolves to a property"), FSensorInterfaceUtils::GetPresetOwnedProperties(Lidar, Lidar->SensorPreset).Num(), LidarPaths.Num());
    return true;
}

// ----------------------------------------------------------------------------
// The editor: owned fields are read-only while the preset is assigned
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPresetLockCanEditChangeTest,
    "RealisticSensors.PresetLock.CanEditChange", TestFlags)

bool FRSPresetLockCanEditChangeTest::RunTest(const FString& Parameters)
{
    const FProperty* PositiveThreshold = FindFProperty<FProperty>(FDVSConfig::StaticStruct(), GET_MEMBER_NAME_CHECKED(FDVSConfig, PositiveThreshold));
    const FProperty* LogEpsilon = FindFProperty<FProperty>(FDVSConfig::StaticStruct(), GET_MEMBER_NAME_CHECKED(FDVSConfig, LogEpsilon));
    const FProperty* ImageWidth = FindFProperty<FProperty>(UCameraSensorBase::StaticClass(), GET_MEMBER_NAME_CHECKED(UCameraSensorBase, ImageWidth));
    const FProperty* FOVAngle = FindFProperty<FProperty>(USceneCaptureComponent2D::StaticClass(), GET_MEMBER_NAME_CHECKED(USceneCaptureComponent2D, FOVAngle));
    const FProperty* SensorWidth = FindFProperty<FProperty>(FPostProcessSettings::StaticStruct(), GET_MEMBER_NAME_CHECKED(FPostProcessSettings, DepthOfFieldSensorWidth));
    const FProperty* Fstop = FindFProperty<FProperty>(FPostProcessSettings::StaticStruct(), GET_MEMBER_NAME_CHECKED(FPostProcessSettings, DepthOfFieldFstop));
    const FProperty* Channels = FindFProperty<FProperty>(FLiDARScanConfig::StaticStruct(), GET_MEMBER_NAME_CHECKED(FLiDARScanConfig, Channels));
    const FProperty* NoiseSeed = FindFProperty<FProperty>(FLiDARNoiseConfig::StaticStruct(), GET_MEMBER_NAME_CHECKED(FLiDARNoiseConfig, NoiseSeed));
    if (!PositiveThreshold || !LogEpsilon || !ImageWidth || !FOVAngle || !SensorWidth || !Fstop || !Channels || !NoiseSeed)
    {
        AddError(TEXT("a property is missing"));
        return false;
    }

    UDVSSensor* Dvs = NewObject<UDVSSensor>(GetTransientPackage());
    TestTrue(TEXT("DVS, no preset: Config.PositiveThreshold is editable"), Dvs->CanEditChange(PositiveThreshold));
    Dvs->SensorPreset = NewPreset<UDVSSensorPreset_DAVIS346>(TEXT("DA_Test_Edit_DAVIS346"));
    TestFalse(TEXT("DVS with a preset: Config.PositiveThreshold (owned) is read-only"), Dvs->CanEditChange(PositiveThreshold));
    TestFalse(TEXT("...ImageWidth (owned) is read-only, outside any session"), Dvs->CanEditChange(ImageWidth));
    TestFalse(TEXT("...FOVAngle (owned: the preset has a focal length) is read-only"), Dvs->CanEditChange(FOVAngle));
    TestFalse(TEXT("...PostProcessSettings.DepthOfFieldSensorWidth (owned) is read-only"), Dvs->CanEditChange(SensorWidth));
    TestTrue(TEXT("...Config.LogEpsilon (not owned) is editable"), Dvs->CanEditChange(LogEpsilon));
    TestTrue(TEXT("...PostProcessSettings.DepthOfFieldFstop (not owned) is editable"), Dvs->CanEditChange(Fstop));
    Dvs->SensorPreset = NewPreset<UDVSSensorPreset>(TEXT("DA_Test_Edit_NoFocal"));
    TestTrue(TEXT("DVS with a preset without a focal length: FOVAngle is editable"), Dvs->CanEditChange(FOVAngle));
    Dvs->SensorPreset = nullptr;
    TestTrue(TEXT("DVS, preset cleared: Config.PositiveThreshold is editable again"), Dvs->CanEditChange(PositiveThreshold));

    ULiDARSensor* Lidar = NewObject<ULiDARSensor>(GetTransientPackage());
    Lidar->SensorPreset = NewPreset<ULiDARSensorPreset_VLP16>(TEXT("DA_Test_Edit_VLP16"));
    TestFalse(TEXT("LiDAR with a preset: ScanConfig.Channels (owned) is read-only"), Lidar->CanEditChange(Channels));
    TestTrue(TEXT("...NoiseConfig.NoiseSeed (not owned) is editable"), Lidar->CanEditChange(NoiseSeed));
    Lidar->SensorPreset = nullptr;
    TestTrue(TEXT("LiDAR, preset cleared: ScanConfig.Channels is editable again"), Lidar->CanEditChange(Channels));
    return true;
}

// ----------------------------------------------------------------------------
// The editor: assigning a preset stamps it at once
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPresetLockEditorStampTest,
    "RealisticSensors.PresetLock.EditorStampOnAssignment", TestFlags)

bool FRSPresetLockEditorStampTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    DeleteOutputDir(TEXT("EditorStamp"));
    Fx.Controller->OutputPath = OutputDir(TEXT("EditorStamp"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    AddExpectedErrorPlain(TEXT("'ImageWidth/ImageHeight' is fixed for a session"), EAutomationExpectedErrorFlags::Contains, 1);

    // A DVS that is not initialized: every owned field takes the preset's value at once.
    UDVSSensor* Dvs = AddDvs(Fx, TEXT("DvsStamp"), nullptr);
    FProperty* DvsPresetProp = Dvs->GetPresetProperty();
    UDVSSensorPreset* Davis = NewPreset<UDVSSensorPreset_DAVIS346>(TEXT("DA_Test_Stamp_DAVIS346"));
    if (!TestTrue(TEXT("precondition: the DVS's raster and thresholds are not DAVIS346's"),
            Dvs->ImageWidth != Davis->ResolutionX && !FMath::IsNearlyEqual(Dvs->Config.PositiveThreshold, Davis->PositiveThreshold)
                && !FMath::IsNearlyEqual(Dvs->PostProcessSettings.DepthOfFieldSensorWidth, Davis->GetSensorWidthMm())))
    {
        return false;
    }
    EditorEdit(Dvs, DvsPresetProp, [Dvs, Davis] { Dvs->SensorPreset = Davis; });
    TestEqual(TEXT("DVS: the preset's width, at once"), Dvs->ImageWidth, Davis->ResolutionX);
    TestEqual(TEXT("DVS: the preset's height"), Dvs->ImageHeight, Davis->ResolutionY);
    TestEqual(TEXT("DVS: the preset's FOV"), Dvs->FOVAngle, Davis->ComputeFOVDegrees(), 1e-4f);
    TestEqual(TEXT("DVS: the preset's positive threshold"), Dvs->Config.PositiveThreshold, Davis->PositiveThreshold);
    TestEqual(TEXT("DVS: the preset's negative sigma"), Dvs->Config.SigmaNegative, Davis->SigmaNegative);
    TestEqual(TEXT("DVS: the preset's sensor width for the optics"), Dvs->PostProcessSettings.DepthOfFieldSensorWidth, Davis->GetSensorWidthMm(), 1e-4f);
    TestTrue(TEXT("DVS: ...with its override on"), static_cast<bool>(Dvs->PostProcessSettings.bOverride_DepthOfFieldSensorWidth));
    TestFalse(TEXT("DVS: not initialized by the stamp"), Dvs->IsInitialized());

    // A LiDAR: its ScanConfig at once.
    ULiDARSensor* Lidar = AddLidar(Fx, TEXT("LidarStamp"), nullptr);
    ULiDARSensorPreset* Os128 = NewPreset<ULiDARSensorPreset_OS1_128>(TEXT("DA_Test_Stamp_OS1_128"));
    TestTrue(TEXT("precondition: the LiDAR's channels are not OS1-128's"), Lidar->ScanConfig.Channels != Os128->Channels);
    EditorEdit(Lidar, Lidar->GetPresetProperty(), [Lidar, Os128] { Lidar->SensorPreset = Os128; });
    TestEqual(TEXT("LiDAR: the preset's channels, at once"), Lidar->ScanConfig.Channels, Os128->Channels);
    TestEqual(TEXT("LiDAR: the preset's points per second"), Lidar->ScanConfig.PointsPerSecond, Os128->PointsPerSecond);
    TestEqual(TEXT("LiDAR: the preset's max range, in cm"), Lidar->ScanConfig.MaxRange, Os128->MaxRangeM * 100.0f, 1e-3f);

    // While a session records the DVS, a preset of ANOTHER raster is refused (its raster is
    // session-fixed) and the assignment is put back: the sensor keeps DAVIS346 and its raster.
    Fx.Controller->StartCapturing();
    if (!Dvs->IsInitialized())
    {
        AddError(TEXT("the DVS did not initialize under this RHI -- the mid-session half cannot run."));
        Fx.Controller->StopCapturing();
        return false;
    }
    UDVSSensorPreset* Explorer = NewPreset<UDVSSensorPreset_DVXplorer>(TEXT("DA_Test_Stamp_DVXplorer"));
    TestTrue(TEXT("precondition: DVXplorer's raster is not DAVIS346's"), Explorer->ResolutionX != Davis->ResolutionX);
    EditorEdit(Dvs, DvsPresetProp, [Dvs, Explorer] { Dvs->SensorPreset = Explorer; });
    TestTrue(TEXT("mid-session, another raster: the assignment is put back"), Dvs->SensorPreset == Davis);
    TestEqual(TEXT("...and the raster in force is unchanged"), Dvs->ImageWidth, Davis->ResolutionX);
    TestEqual(TEXT("...and so are the thresholds (nothing was stamped)"), Dvs->Config.PositiveThreshold, Davis->PositiveThreshold);
    TestTrue(TEXT("...and the sensor is still initialized"), Dvs->IsInitialized());
    Fx.Controller->StopCapturing();
    DeleteOutputDir(TEXT("EditorStamp"));
    return true;
}

// ----------------------------------------------------------------------------
// The stage bake (editor Python) refuses what the RPC refuses
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPresetLockStageBakeTest,
    "RealisticSensors.PresetLock.StageBakeRefuses", TestFlags)

bool FRSPresetLockStageBakeTest::RunTest(const FString& Parameters)
{
    // setup_stage.py bakes stage.json through rs_property_paths in the editor's Python: the test runs
    // that module, as the bake does. An editor without Python cannot bake a stage either.
    if (!FModuleManager::Get().IsModuleLoaded(TEXT("PythonScriptPlugin")))
    {
        AddError(TEXT("PythonScriptPlugin is not loaded: the stage bake (editor Python) cannot be exercised"));
        return false;
    }
    RealisticSensorsTests::FControllerFixture Fx;
    AddExpectedErrorPlain(TEXT("is owned by the preset"), EAutomationExpectedErrorFlags::Contains, 3);

    UDVSSensorPreset* Davis = NewPreset<UDVSSensorPreset_DAVIS346>(TEXT("DA_Test_Bake_DAVIS346"));
    UDVSSensor* Dvs = AddDvs(Fx, TEXT("DvsBake"), Davis);
    ULiDARSensor* Lidar = AddLidar(Fx, TEXT("LidarBake"), NewPreset<ULiDARSensorPreset_VLP16>(TEXT("DA_Test_Bake_VLP16")));
    const float PositiveBefore = Dvs->Config.PositiveThreshold;
    const float NegativeBefore = Dvs->Config.NegativeThreshold;
    const int32 WidthBefore = Dvs->ImageWidth;
    if (!TestTrue(TEXT("precondition: the dict's values differ from the sensors'"),
            !FMath::IsNearlyEqual(PositiveBefore, 0.9f) && !FMath::IsNearlyEqual(NegativeBefore, 0.8f) && WidthBefore != 100
                && !FMath::IsNearlyEqual(Dvs->Config.LogEpsilon, 0.005f) && Lidar->ScanConfig.Channels != 7))
    {
        return false;
    }

    const FString Script = FString::Printf(TEXT(
        "import unreal\n"
        "import rs_property_paths\n"
        "dvs = unreal.find_object(None, '%s')\n"
        "lidar = unreal.find_object(None, '%s')\n"
        "rs_property_paths.apply_properties(dvs, {'Config.PositiveThreshold': 0.9, 'Config': {'NegativeThreshold': 0.8},\n"
        "                                         'image_width': 100, 'Config.LogEpsilon': 0.005})\n"
        "rs_property_paths.apply_properties(lidar, {'ScanConfig.Channels': 7, 'SensorPreset': {'type': 'asset', 'value': ''}})\n"),
        *Dvs->GetPathName(), *Lidar->GetPathName());
    const FString ScriptPath = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("PresetLockStageBake.py"));
    if (!FFileHelper::SaveStringToFile(Script, *ScriptPath))
    {
        AddError(FString::Printf(TEXT("cannot write %s"), *ScriptPath));
        return false;
    }
    GEngine->Exec(Fx.World, *FString::Printf(TEXT("py %s"), *ScriptPath));   // the path has no spaces (Saved/Automation)

    TestEqual(TEXT("the key the preset does not own was applied (the bake ran)"), Dvs->Config.LogEpsilon, 0.005f, 1e-6f);
    TestEqual(TEXT("an owned key was not applied"), Dvs->Config.PositiveThreshold, PositiveBefore);
    TestEqual(TEXT("an owned member of a struct dict was not applied"), Dvs->Config.NegativeThreshold, NegativeBefore);
    TestEqual(TEXT("an owned field spelled in snake_case was not applied"), Dvs->ImageWidth, WidthBefore);
    TestNull(TEXT("the LiDAR's preset was cleared by the same dict"), Lidar->SensorPreset.Get());
    TestEqual(TEXT("...so the field it owned is the stage's"), Lidar->ScanConfig.Channels, 7);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
