// SensorExportContractTests.cpp — output-tree facts that used to be silently wrong
// (found while building the sink golden, 2026-09-24).
//
//   SensorFolderIsFullComponentName   a sensor's folder is its FULL component name: Cam_1 and
//                                     Cam_2 (and P1 / P2) on one host get distinct folders.
//                                     Stripping a numeric suffix put them in one folder, where
//                                     they overwrote each other with no warning.
//   CameraConfigDescribesProjection   sensor_config.json says which projection the camera
//                                     renders with and carries THAT model: an orthographic
//                                     camera exported pinhole intrinsics from FOVAngle (which
//                                     an ortho render never reads) and no ortho width.
//   ConfigSensorTypeIsTheBareName     sensor_config.json `sensor_type` is the bare ESensorType
//                                     name, and the cube and depth have their own (testbed 2.1d
//                                     D6): the flat camera "RGBCamera", the cube "RGBCubeCamera"
//                                     (it wrote the flat camera's "ESensorType::RGBCamera"), depth
//                                     "DepthCamera" (it wrote "ESensorType::RGBDepthCamera").
//   CameraConfigReportsShowFlagSettings
//                                     sensor_config.json lists the show flags the capture was
//                                     told to change (a flow sensor that does not draw the
//                                     landscape says so); a sensor that sets none has no such
//                                     key, so its config bytes are what they were.
//   ActorFolderIsRsNameOrFullName     a host's folder is its RS_Name, else its FULL FName —
//                                     never the editor label (absent in a cooked build);
//                                     two hosts with one RS_Name are an Error.
//   SanitizePathName                  separators, forbidden and control characters, trailing
//                                     dots and Windows device names never reach a path.
//   Api.AttachSensorNaming            attach_sensor defaults the name to the type and refuses
//                                     a taken or unsafe name (no engine "_<N>" folders).
//   Api.AttachSensorRefusesUnknownControlMode
//                                     attach_sensor refuses a control_mode that names no mode
//                                     (-32602) and leaves no component behind; it attached
//                                     the sensor in World mode. "WorldPriority" (deleted, RS
//                                     ADR-0039) is such a value now. A control_mode that is
//                                     present but not a string (null, number, array, object)
//                                     is refused too, not read as absent.
//   Api.AttachSensorRefusesAPathThatDoesNotApply
//                                     attach_sensor is strict (testbed 2.1d A2): one config path
//                                     that does not apply (an unknown property or member, a value
//                                     that cannot be applied) refuses the whole call, -32004 with
//                                     data {reason: "config_path_invalid", field, fields}, and no
//                                     component is left on the host. It attached the sensor on its
//                                     class defaults and reported the paths in a `skipped` list.
//                                     A retry under the refused call's name attaches at once (the
//                                     refused component is unhashed when it is destroyed).
//   Api.DetachFreesTheName            a sensor detached by detach_sensor gives its name back at once:
//                                     attach_sensor with the same name on the same host attaches (it
//                                     was name_in_use until garbage collection).
//   Api.DetachTheSameNameTwice        attach "X", detach, attach "X", detach: no fatal, and the name
//                                     is free after each detach (the second rename must not collide
//                                     with the first released component).
//   Api.ConfigSetsWholeArrays         a config value that is a JSON array REPLACES a TArray property
//                                     (attach_sensor and configure_sensor): struct elements from
//                                     objects by member name, enums by name, names from strings.
//                                     A bad element or a non-array value does not apply: the call
//                                     is refused (-32004) and the property is as it was — never a
//                                     half-built array — and so is every other key of the call.
//                                     A key or member key holding a NUL is no path (UE 5.8's JSON
//                                     reader keeps it): refused, never read as the name before it.
//   Api.ConfigArrayRules              what an array path is refused for (configure_sensor refuses
//                                     the call, -32004, nothing changed): an array the sensor keeps
//                                     for itself (not editable, or transient — the cube's
//                                     CaptureComponents); an element member of the wrong JSON type
//                                     ("Quality": "abc"); any array on a sensor that is already
//                                     initialized.
//   Segmentation.TickFlushFollowsOwner
//                                     segmentation defers its instance-map write to a tick
//                                     flush only where an owner flushes per tick: World mode
//                                     in a world with a sensor world subsystem. Not Group, not
//                                     Manual, and not World in a world without the subsystem.
//   RescanKeepsInstanceNumber         a rescan of a registered, active actor keeps its instance
//                                     number (the world's record) and its class at rest
//                                     (the one-draw kind it was written for went: RS ADR-0052).
//   UntagRetagRescanKeepsIdentity     untag -> retag puts the mesh back on its first number,
//                                     recorded as class 7, and a later rescan keeps it.
//   RetagActiveToNewClass             a retag to another class while registered ends the
//                                     period ("reclassified") and re-registers the new class.
//   InvalidRetagIsUnlabeled           a retag to a value that resolves to no class ends the
//                                     period as "unlabeled" (not "reclassified"); a later valid
//                                     retag re-opens it.
//   FolderCollisionRefused            two hosts with one RS_Name: the second sensor on the
//                                     folder is REFUSED for the session (not initialized, not
//                                     captured) and start_recording names it; so is one that
//                                     registers mid-session.
//   RefusedWhileAlreadyInitialized    a sensor initialized by an earlier session and refused
//                                     now is not captured, and is reported.
//   RegistrationAddsNoRsNameTag       seg adds NO RS_Name tag to an actor it registers — not to
//                                     an untagged one (it is exported under its FName as it is),
//                                     not beside a refused one — however often it registers it.
//   ReusedSessionNameNoFalseCollision a collision is judged against sensors assigned in THIS
//                                     session only, never another sensor's stale OutputPath.
//   UnsafeRsNameRefused               an RS_Name value that is not a safe folder name is not
//                                     identity (loud Error, the FName is used), and
//                                     set_actor_tags refuses to write one.
//   RsNameReaderAgreesWithResolver    the RS_Name reader at BOTH depths, fixture by fixture,
//                                     against GetRsActorName / NameForLookup /
//                                     RS::Thermal::MakeActorKeyName — and it logs nothing
//
// (Another such fact, same-path async writes, is RealisticSensors.Sink.FileSink.
// SamePathWritesLandInSubmissionOrder.)
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Export+RealisticSensors.Segmentation
//                +RealisticSensors.Api.AttachSensorNaming; Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/SceneCaptureSensor.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "CameraSensors/DepthSensor.h"
#include "CameraSensors/OpticalFlowSensor.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Thermal/ThermalLevelKeys.h"
#include "LiDARSensors/LiDARSensor.h"
#include "Api/SensorApiSubsystem.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/RsNameRegistry.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "InertialSensors/IMUSensor.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Policies/CondensedJsonPrintPolicy.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** configure_sensor on the wire (the /rpc route; the caller has reset ApiToken) with `config` as given.
     *  @return "<applied>" when the call succeeded; for a -32004 config_path_invalid refusal its data.fields,
     *          each without the "config." prefix, sorted and joined with ","; anything else as
     *          "<code N reason R>". */
    FString ConfigureRefusal(USensorApiSubsystem* Api, const FString& SensorId, const TCHAR* ConfigJson)
    {
        const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "configure_sensor", "params": {"sensor_id": "%s", "config": %s}})"),
            *SensorId, ConfigJson));
        if (R.Body.IsValid() && R.Body->HasField(TEXT("result"))) { return TEXT("<applied>"); }
        if (R.ErrorCode() != -32004 || R.ErrorDataString(TEXT("reason")) != TEXT("config_path_invalid"))
        {
            return FString::Printf(TEXT("<code %d reason %s>"), R.ErrorCode(), *R.ErrorDataString(TEXT("reason")));
        }
        TArray<FString> Fields;
        if (const TSharedPtr<FJsonObject> Data = R.ErrorData()) { Data->TryGetStringArrayField(TEXT("fields"), Fields); }
        for (FString& F : Fields) { F.RemoveFromStart(TEXT("config.")); }
        Fields.Sort();
        return FString::Join(Fields, TEXT(","));
    }

    FString ContractTestDir()
    {
        return FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                               TEXT("RealisticSensorsTests"), TEXT("ExportContract"));
    }

    /** The sensor_config.json object a camera writes, parsed back from the TEXT it writes. */
    TSharedPtr<FJsonObject> ConfigOf(const UCameraSensorBase& Camera)
    {
        FSensorMetadataBuilder Builder;
        Camera.PopulateConfigMetadata(Builder);
        TSharedPtr<FJsonObject> Root;
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Builder.ToJSON()), Root);
        return Root;
    }

    bool IsNullField(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key)
    {
        const TSharedPtr<FJsonValue> V = Obj.IsValid() ? Obj->TryGetField(Key) : nullptr;
        return V.IsValid() && V->Type == EJson::Null;
    }

    double NumberAt(const TSharedPtr<FJsonObject>& Root, const TCHAR* Object, const TCHAR* Key)
    {
        const TSharedPtr<FJsonObject>* Sub = nullptr;
        double V = -1.0;
        return (Root.IsValid() && Root->TryGetObjectField(Object, Sub) && (*Sub)->TryGetNumberField(Key, V)) ? V : -1.0;
    }
}

// ----------------------------------------------------------------------------
// A sensor's folder is its full component name
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportSensorFolderFullNameTest,
    "RealisticSensors.Export.SensorFolderIsFullComponentName",
    TestFlags)

bool FRSExportSensorFolderFullNameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS)
    {
        AddError(TEXT("USensorWorldSubsystem missing on the transient test world."));
        return false;
    }

    // "_<digits>" and bare trailing digits: the two suffix shapes that used to be stripped.
    const TCHAR* Names[] = { TEXT("Cam_1"), TEXT("Cam_2"), TEXT("P1"), TEXT("P2") };
    TArray<UTestSensor*> Sensors;
    for (const TCHAR* Name : Names)
    {
        UTestSensor* Sensor = NewObject<UTestSensor>(Fx.HostActor, FName(Name));
        Sensor->GetCommonSettings().ControlMode = ESensorControlMode::World;
        Fx.HostActor->AddInstanceComponent(Sensor);
        Sensor->RegisterComponent();
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(Sensor));
        Sensors.Add(Sensor);
    }

    // The real assignment: a world session gives every registered sensor its export path.
    if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("ExportFolderNames"), TEXT("RealisticSensorsTests")))
    {
        AddError(TEXT("the world session did not start"));
        return false;
    }

    TSet<FString> Folders;
    for (int32 i = 0; i < Sensors.Num(); ++i)
    {
        const FString Base = Sensors[i]->GetExportBasePath();
        TestEqual(FString::Printf(TEXT("%s: sensor name is the component name"), Names[i]),
            Sensors[i]->GetSensorName(), FString(Names[i]));
        TestEqual(FString::Printf(TEXT("%s: folder is <host>/%s (got %s)"), Names[i], Names[i], *Base),
            FPaths::GetCleanFilename(Base), FString(Names[i]));
        Folders.Add(Base);
    }
    TestEqual(TEXT("four sensors on one host, four distinct folders"), Folders.Num(), Sensors.Num());

    WS->StopRecording();
    IFileManager::Get().DeleteDirectory(
        *FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), TEXT("ExportFolderNames")),
        /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// A host's folder is its RS_Name, else its full FName — never the label
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportActorFolderTest,
    "RealisticSensors.Export.ActorFolderIsRsNameOrFullName",
    TestFlags)

bool FRSExportActorFolderTest::RunTest(const FString& Parameters)
{
    // Owner decision 2026-09-25 (RS ADR-0024 amendment): identical in editor and cooked builds, so
    // the editor label — which a cooked build does not have — must never name the folder, and the
    // FName is used whole (stripping made BP_X_C_0 and BP_X_C_1 share one folder).
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }

    auto SpawnHost = [&Fx](const TCHAR* FName_, const TCHAR* RsName, const TCHAR* Label)
    {
        FActorSpawnParameters P;
        P.Name = FName(FName_);
        AActor* A = Fx.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        if (RsName) { A->Tags.Add(FName(*FString::Printf(TEXT("RS_Name=%s"), RsName))); }
        A->SetActorLabel(Label);
        return A;
    };
    auto AddSensor = [WS](AActor* Host, const TCHAR* Name)
    {
        UTestSensor* S = NewObject<UTestSensor>(Host, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::World;
        Host->AddInstanceComponent(S);
        S->RegisterComponent();
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    };
    AActor* Tagged = SpawnHost(TEXT("BP_Drone_C_0"), TEXT("Drone"), TEXT("Pretty Label"));
    AActor* Untagged0 = SpawnHost(TEXT("BP_Drone_C_1"), nullptr, TEXT("Same Label"));
    AActor* Untagged1 = SpawnHost(TEXT("BP_Drone_C_2"), nullptr, TEXT("Same Label"));
    UTestSensor* A = AddSensor(Tagged, TEXT("Cam"));
    UTestSensor* B = AddSensor(Untagged0, TEXT("Cam"));
    UTestSensor* C = AddSensor(Untagged1, TEXT("Cam"));

    TestEqual(TEXT("tagged: the RS_Name value"), FRsNameRegistry::NameForLookup(Tagged), FString(TEXT("Drone")));
    TestEqual(TEXT("untagged: the full FName, not the label"), FRsNameRegistry::NameForLookup(Untagged0),
        FString(TEXT("BP_Drone_C_1")));

    if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("ExportActorFolders"), TEXT("RealisticSensorsTests")))
    {
        AddError(TEXT("the world session did not start"));
        return false;
    }
    auto HostFolder = [](UTestSensor* S) { return FPaths::GetCleanFilename(FPaths::GetPath(S->GetExportBasePath())); };
    TestEqual(TEXT("tagged host folder"), HostFolder(A), FString(TEXT("Drone")));
    TestEqual(TEXT("untagged host folder is its FName"), HostFolder(B), FString(TEXT("BP_Drone_C_1")));
    TestEqual(TEXT("two same-label, same-class hosts: two folders"), HostFolder(C), FString(TEXT("BP_Drone_C_2")));
    WS->StopRecording();

    // Two hosts with ONE RS_Name value would share a folder: the second is refused, with an Error
    // naming both (the refusal itself: RealisticSensors.Export.FolderCollisionRefused).
    AActor* Twin = SpawnHost(TEXT("BP_Drone_C_3"), TEXT("Drone"), TEXT("Twin"));
    AddSensor(Twin, TEXT("Cam"));
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    // The refused host is not held, under the name of a host that is: the refusal's Error says so,
    // and the not-held Warning is NOT said beside it (USensorWorldSubsystem::IsHostOfARefusedSensor).
    RealisticSensorsTests::FTextCapture NotHeldSaid(RealisticSensorsTests::NotHeldNameText());
    WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("ExportActorFolders"), TEXT("RealisticSensorsTests"));
    TestEqual(TEXT("no not-held Warning beside the refusal"), NotHeldSaid.Num(), 0);
    WS->StopRecording();

    IFileManager::Get().DeleteDirectory(
        *FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), TEXT("ExportActorFolders")),
        /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// SanitizePathName: one safe path segment on every file system
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportSanitizePathNameTest,
    "RealisticSensors.Export.SanitizePathName",
    TestFlags)

bool FRSExportSanitizePathNameTest::RunTest(const FString& Parameters)
{
    const TPair<const TCHAR*, const TCHAR*> Cases[] = {
        { TEXT("Cam_1"), TEXT("Cam_1") },
        { TEXT("Test Actor:1"), TEXT("Test_Actor_1") },
        { TEXT("a/b\\c*?\"<>|"), TEXT("a_b_c______") },
        { TEXT("a\tb\x7F"), TEXT("a_b_") },
        { TEXT("."), TEXT("_") },
        { TEXT(".."), TEXT("__") },
        { TEXT("Cam."), TEXT("Cam_") },
        { TEXT("CON"), TEXT("_CON") },
        { TEXT("con.txt"), TEXT("_con.txt") },
        { TEXT("Nul"), TEXT("_Nul") },
        { TEXT("COM1"), TEXT("_COM1") },
        { TEXT("LPT9"), TEXT("_LPT9") },
        { TEXT("COM0"), TEXT("COM0") },
        { TEXT("CONSOLE"), TEXT("CONSOLE") },
        { TEXT(""), TEXT("_") },
    };
    for (const TPair<const TCHAR*, const TCHAR*>& Case : Cases)
    {
        TestEqual(FString::Printf(TEXT("SanitizePathName(\"%s\")"), Case.Key),
            FSensorExportUtils::SanitizePathName(Case.Key), FString(Case.Value));
    }
    TestTrue(TEXT("a safe name is safe"), FSensorExportUtils::IsSafePathName(TEXT("BP_Drone_C_1")));
    TestFalse(TEXT("a device name is not"), FSensorExportUtils::IsSafePathName(TEXT("AUX")));
    return true;
}

// ----------------------------------------------------------------------------
// attach_sensor names the component: the type by default, never an engine "_<N>"
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSApiAttachSensorNamingTest,
    "RealisticSensors.Api.AttachSensorNaming",
    TestFlags)

bool FRSApiAttachSensorNamingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }

    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }
    auto Attach = [&](const TCHAR* Name, int32& Code, FString& Msg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        P->SetStringField(TEXT("type_name"), TEXT("IMUSensor"));
        P->SetStringField(TEXT("control_mode"), TEXT("Manual"));
        P->SetBoolField(TEXT("ensure_controller"), false);
        if (Name) { P->SetStringField(TEXT("name"), Name); }
        Code = 0;
        Msg.Reset();
        return Api->InvokeMethod(TEXT("attach_sensor"), P, Code, Msg);
    };
    int32 Code = 0;
    FString Msg;

    const TSharedPtr<FJsonObject> First = Attach(nullptr, Code, Msg);
    FString Id;
    TestTrue(FString::Printf(TEXT("no name: attached (%d %s)"), Code, *Msg), First.IsValid() && First->TryGetStringField(TEXT("sensor_id"), Id));
    TestTrue(FString::Printf(TEXT("no name: the component is named for the type (got %s)"), *Id), Id.EndsWith(TEXT("::IMUSensor")));

    TestFalse(TEXT("a second unnamed sensor of the type is refused, not renamed IMUSensor_1"), Attach(nullptr, Code, Msg).IsValid());
    TestTrue(FString::Printf(TEXT("...with a clear error (got: %s)"), *Msg), Msg.Contains(TEXT("already in use")));

    for (const TCHAR* Bad : { TEXT("CON"), TEXT("Cam."), TEXT("a/b"), TEXT("has space") })
    {
        TestFalse(FString::Printf(TEXT("'%s' is refused"), Bad), Attach(Bad, Code, Msg).IsValid());
        TestTrue(FString::Printf(TEXT("'%s': the error says why (got: %s)"), Bad, *Msg), Msg.Contains(TEXT("not a safe folder name")));
    }
    TestTrue(FString::Printf(TEXT("'Imu_2' attaches (%d %s)"), Code, *Msg), Attach(TEXT("Imu_2"), Code, Msg).IsValid());
    return true;
}

// ----------------------------------------------------------------------------
// attach_sensor refuses a control_mode that names no mode
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSApiAttachSensorUnknownControlModeTest,
    "RealisticSensors.Api.AttachSensorRefusesUnknownControlMode",
    TestFlags)

bool FRSApiAttachSensorUnknownControlModeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }

    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }
    auto Attach = [&](const TCHAR* Mode, int32& Code, FString& Msg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        P->SetStringField(TEXT("type_name"), TEXT("IMUSensor"));
        P->SetStringField(TEXT("name"), TEXT("Imu"));
        P->SetStringField(TEXT("control_mode"), Mode);
        P->SetBoolField(TEXT("ensure_controller"), false);
        Code = 0;
        Msg.Reset();
        return Api->InvokeMethod(TEXT("attach_sensor"), P, Code, Msg);
    };
    int32 Code = 0;
    FString Msg;

    // WorldPriority was a mode until RS ADR-0039 deleted it; NoSuchMode never was one.
    for (const TCHAR* Bad : { TEXT("WorldPriority"), TEXT("NoSuchMode"), TEXT("") })
    {
        TestFalse(FString::Printf(TEXT("control_mode '%s' is refused"), Bad), Attach(Bad, Code, Msg).IsValid());
        TestEqual(FString::Printf(TEXT("'%s': invalid params"), Bad), Code, -32602);
        TestTrue(FString::Printf(TEXT("'%s': the error names the parameter and the modes (got: %s)"), Bad, *Msg),
            Msg.Contains(TEXT("'control_mode'")) && Msg.Contains(TEXT("'Manual', 'Group', 'World'")));
    }
    // Present but not a string: refused, naming the type — not read as "absent" (a World sensor).
    {
        struct FCase { TSharedPtr<FJsonValue> Value; const TCHAR* Type; };
        const FCase Cases[] = {
            { MakeShared<FJsonValueNull>(),                                   TEXT("null") },
            { MakeShared<FJsonValueNumber>(2.0),                              TEXT("a number") },
            { MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>()),  TEXT("an array") },
            { MakeShared<FJsonValueObject>(MakeShared<FJsonObject>()),        TEXT("an object") },
        };
        for (const FCase& Case : Cases)
        {
            TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
            P->SetStringField(TEXT("actor_id"), Host->GetName());
            P->SetStringField(TEXT("type_name"), TEXT("IMUSensor"));
            P->SetStringField(TEXT("name"), TEXT("Imu"));
            P->SetField(TEXT("control_mode"), Case.Value);
            P->SetBoolField(TEXT("ensure_controller"), false);
            Code = 0;
            Msg.Reset();
            TestFalse(FString::Printf(TEXT("control_mode given as %s is refused"), Case.Type),
                Api->InvokeMethod(TEXT("attach_sensor"), P, Code, Msg).IsValid());
            TestEqual(FString::Printf(TEXT("%s: invalid params"), Case.Type), Code, -32602);
            TestTrue(FString::Printf(TEXT("%s: the error names the type (got: %s)"), Case.Type, *Msg),
                Msg.Contains(TEXT("'control_mode' must be a string")) && Msg.EndsWith(FString::Printf(TEXT("got %s"), Case.Type)));
        }
        TestEqual(TEXT("no refusal left a sensor component on the host"),
            Host->GetComponentsByInterface(USensorInterface::StaticClass()).Num(), 0);
    }

    // The refusals left nothing behind: the same name still attaches, in the mode asked for.
    const TSharedPtr<FJsonObject> Ok = Attach(TEXT("manual"), Code, Msg);   // matched case-insensitively
    TestTrue(FString::Printf(TEXT("a valid mode attaches under the same name (%d %s)"), Code, *Msg), Ok.IsValid());
    TArray<UActorComponent*> Sensors = Host->GetComponentsByInterface(USensorInterface::StaticClass());
    if (TestEqual(TEXT("one sensor component on the host"), Sensors.Num(), 1))
    {
        TestTrue(TEXT("...in Manual mode"),
            Cast<ISensorInterface>(Sensors[0])->GetCommonSettings().ControlMode == ESensorControlMode::Manual);
    }
    return true;
}

// ----------------------------------------------------------------------------
// attach_sensor refuses a config path that does not apply
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSApiAttachSensorRefusesUnappliedPathTest,
    "RealisticSensors.Api.AttachSensorRefusesAPathThatDoesNotApply",
    TestFlags)

bool FRSApiAttachSensorRefusesUnappliedPathTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();

    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }
    // attach_sensor on the wire (the /rpc route), as a client sends it: an IMU, Manual, `config` as given.
    auto Attach = [&](const TCHAR* Name, const TCHAR* ConfigJson)
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "attach_sensor", "params": {"actor_id": "%s", "type_name": "IMUSensor", "name": "%s", "control_mode": "Manual", "ensure_controller": false, "config": %s}})"),
            *Host->GetName(), Name, ConfigJson));
    };
    auto FieldsOf = [](const RealisticSensorsTests::FRpcReply& R)
    {
        TArray<FString> Fields;
        if (const TSharedPtr<FJsonObject> Data = R.ErrorData()) { Data->TryGetStringArrayField(TEXT("fields"), Fields); }
        return FString::Join(Fields, TEXT(","));
    };
    auto Left = [Host](const TCHAR* Name)
    {
        int32 N = 0;
        for (UActorComponent* C : Host->GetComponentsByInterface(USensorInterface::StaticClass()))
        {
            N += (C && IsValid(C) && C->GetName() == Name) ? 1 : 0;
        }
        return N;
    };

    // One path that applies, two that do not resolve (an unknown property, an unknown struct member).
    {
        const RealisticSensorsTests::FRpcReply R = Attach(TEXT("ImuMixed"),
            TEXT(R"({"FlushInterval": 7, "NoSuchProperty": 1, "Config.NoSuchMember": 1})"));
        TestFalse(TEXT("mixed: refused, no result"), R.Body.IsValid() && R.Body->HasField(TEXT("result")));
        TestEqual(FString::Printf(TEXT("mixed: -32004 (%s)"), *R.ErrorMessage()), R.ErrorCode(), -32004);
        TestEqual(TEXT("mixed: data.reason"), R.ErrorDataString(TEXT("reason")), FString(TEXT("config_path_invalid")));
        TestEqual(TEXT("mixed: data.field is the first path that did not apply"), R.ErrorDataString(TEXT("field")),
            FString(TEXT("config.NoSuchProperty")));
        TestEqual(TEXT("mixed: data.fields names every one, in call order"), FieldsOf(R),
            FString(TEXT("config.NoSuchProperty,config.Config.NoSuchMember")));
        TestEqual(TEXT("mixed: no sensor is left on the host"), Left(TEXT("ImuMixed")), 0);

        // The caller fixes the config and retries with the SAME name: it attaches at once, with no garbage
        // collection between. ConditionalBeginDestroy unhashes the refused component, which frees its name
        // (testbed 2.1d T3b checked it; contrast Api.DetachFreesTheName, where DestroyComponent does not).
        const RealisticSensorsTests::FRpcReply Retry = Attach(TEXT("ImuMixed"), TEXT(R"({"FlushInterval": 7})"));
        TestTrue(FString::Printf(TEXT("mixed: a retry under the same name attaches (%d %s)"), Retry.ErrorCode(), *Retry.ErrorMessage()),
            Retry.Body.IsValid() && Retry.Body->HasField(TEXT("result")));
        TestEqual(TEXT("mixed: ...one sensor of that name on the host"), Left(TEXT("ImuMixed")), 1);
    }
    // A path that resolves, with a value that cannot be applied (a string for an array property).
    {
        const RealisticSensorsTests::FRpcReply R = Attach(TEXT("ImuBadValue"),
            TEXT(R"({"FlushInterval": 7, "CommonSettings.Sinks": "files"})"));
        TestEqual(FString::Printf(TEXT("bad value: -32004 (%s)"), *R.ErrorMessage()), R.ErrorCode(), -32004);
        TestEqual(TEXT("bad value: data.fields"), FieldsOf(R), FString(TEXT("config.CommonSettings.Sinks")));
        TestEqual(TEXT("bad value: no sensor is left on the host"), Left(TEXT("ImuBadValue")), 0);
    }
    // A config that applies whole attaches, configured as asked, and the reply carries no `skipped`.
    {
        const RealisticSensorsTests::FRpcReply R = Attach(TEXT("ImuClean"), TEXT(R"({"FlushInterval": 3})"));
        const TSharedPtr<FJsonObject>* Result = nullptr;
        if (!TestTrue(FString::Printf(TEXT("clean: attached (%d %s)"), R.ErrorCode(), *R.ErrorMessage()),
            R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)))
        {
            return false;
        }
        TestFalse(TEXT("clean: the reply has no `skipped` key"), (*Result)->HasField(TEXT("skipped")));
        UIMUSensor* Imu = nullptr;
        for (UActorComponent* C : Host->GetComponentsByInterface(USensorInterface::StaticClass()))
        {
            if (C->GetName() == TEXT("ImuClean")) { Imu = Cast<UIMUSensor>(C); }
        }
        TestTrue(TEXT("clean: ...and the path was applied"), Imu && Imu->FlushInterval == 3);
    }
    return true;
}

// ----------------------------------------------------------------------------
// detach_sensor gives the name back at once
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSApiDetachFreesTheNameTest,
    "RealisticSensors.Api.DetachFreesTheName",
    TestFlags)

bool FRSApiDetachFreesTheNameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();

    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }
    auto Attach = [&]()
    {
        return RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "attach_sensor", "params": {"actor_id": "%s", "type_name": "IMUSensor", "name": "Cam", "control_mode": "Manual", "ensure_controller": false}})"),
            *Host->GetName()));
    };
    auto SensorIdOf = [](const RealisticSensorsTests::FRpcReply& R)
    {
        const TSharedPtr<FJsonObject>* Result = nullptr;
        FString Id;
        if (R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)) { (*Result)->TryGetStringField(TEXT("sensor_id"), Id); }
        return Id;
    };

    const RealisticSensorsTests::FRpcReply First = Attach();
    const FString Id = SensorIdOf(First);
    if (!TestFalse(FString::Printf(TEXT("'Cam' attaches (%d %s)"), First.ErrorCode(), *First.ErrorMessage()), Id.IsEmpty())) { return false; }

    const RealisticSensorsTests::FRpcReply Detached = RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "detach_sensor", "params": {"sensor_id": "%s"}})"), *Id));
    TestEqual(FString::Printf(TEXT("detach_sensor succeeds (%s)"), *Detached.ErrorMessage()), Detached.ErrorCode(), 0);

    // No garbage collection between the two: the name has to be free without one.
    const RealisticSensorsTests::FRpcReply Again = Attach();
    TestEqual(FString::Printf(TEXT("'Cam' attaches again, the same sensor_id (%d %s)"), Again.ErrorCode(), *Again.ErrorMessage()),
        SensorIdOf(Again), Id);
    int32 Live = 0;
    for (UActorComponent* C : Host->GetComponentsByInterface(USensorInterface::StaticClass()))
    {
        Live += (IsValid(C) && C->GetName() == TEXT("Cam")) ? 1 : 0;
    }
    TestEqual(TEXT("one live sensor named 'Cam' on the host"), Live, 1);
    return true;
}

// ----------------------------------------------------------------------------
// detach_sensor of the same name twice
// ----------------------------------------------------------------------------
//
// The second detach renames its component out of the way too, while the first released one is still
// in the object hash (no garbage collection between): a rename onto a taken name is a fatal error.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSApiDetachTheSameNameTwiceTest,
    "RealisticSensors.Api.DetachTheSameNameTwice",
    TestFlags)

bool FRSApiDetachTheSameNameTwiceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();

    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }
    const FString Id = Host->GetName() + TEXT("::X");
    TArray<FString> Released;
    for (int32 Round = 1; Round <= 2; ++Round)
    {
        const RealisticSensorsTests::FRpcReply Attached = RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "attach_sensor", "params": {"actor_id": "%s", "type_name": "IMUSensor", "name": "X", "control_mode": "Manual", "ensure_controller": false}})"),
            *Host->GetName()));
        if (!TestEqual(FString::Printf(TEXT("round %d: 'X' attaches (%s)"), Round, *Attached.ErrorMessage()), Attached.ErrorCode(), 0)) { return false; }
        UActorComponent* Comp = FindObjectFast<UActorComponent>(Host, FName(TEXT("X")));
        if (!TestNotNull(FString::Printf(TEXT("round %d: the component 'X' is on the host"), Round), Comp)) { return false; }

        const RealisticSensorsTests::FRpcReply Detached = RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "detach_sensor", "params": {"sensor_id": "%s"}})"), *Id));
        TestEqual(FString::Printf(TEXT("round %d: detach_sensor succeeds (%s)"), Round, *Detached.ErrorMessage()), Detached.ErrorCode(), 0);
        TestNull(FString::Printf(TEXT("round %d: the name 'X' is free"), Round), FindObjectFast<UActorComponent>(Host, FName(TEXT("X"))));
        Released.Add(Comp->GetName());   // no garbage collection since: still the object it was
    }
    TestTrue(FString::Printf(TEXT("each released component took its own name, RS_Released_X_<N> (%s)"), *FString::Join(Released, TEXT(", "))),
        Released.Num() == 2 && Released[0] != Released[1]
        && Released[0].StartsWith(TEXT("RS_Released_X_")) && Released[1].StartsWith(TEXT("RS_Released_X_")));
    return true;
}

// ----------------------------------------------------------------------------
// A config path can replace a whole array
// ----------------------------------------------------------------------------
//
// Several outputs are switched on inside TArray properties (`Outputs` on DVS / depth / optical
// flow / LiDAR: structs with bEnabled, a subfolder and a type), and the sink list is one
// (`CommonSettings.Sinks`). A config path had to end at a scalar leaf, so a client could not
// reach them: both paths came back in `skipped`.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSApiConfigSetsWholeArraysTest,
    "RealisticSensors.Api.ConfigSetsWholeArrays",
    TestFlags)

bool FRSApiConfigSetsWholeArraysTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();   // ConfigureRefusal posts on the wire
    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }

    auto Parse = [this](const TCHAR* Json) -> TSharedPtr<FJsonObject>
    {
        TSharedPtr<FJsonObject> Obj;
        if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(FString(Json)), Obj) || !Obj.IsValid())
        {
            AddError(FString::Printf(TEXT("test JSON does not parse: %s"), Json));
        }
        return Obj;
    };
    auto Attach = [&](const TCHAR* Type, const TCHAR* Name, const TCHAR* ConfigJson) -> TSharedPtr<FJsonObject>
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        P->SetStringField(TEXT("type_name"), Type);
        P->SetStringField(TEXT("name"), Name);
        P->SetStringField(TEXT("control_mode"), TEXT("Manual"));
        P->SetBoolField(TEXT("ensure_controller"), false);
        P->SetObjectField(TEXT("config"), Parse(ConfigJson));
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> Reply = Api->InvokeMethod(TEXT("attach_sensor"), P, Code, Msg);
        // Strict: an attach that succeeds applied every path (one that did not is -32004).
        if (!Reply.IsValid()) { AddError(FString::Printf(TEXT("attach_sensor %s failed: %d %s"), Name, Code, *Msg)); }
        return Reply;
    };
    auto Configure = [&](const TSharedPtr<FJsonObject>& Attached, const TCHAR* ConfigJson) -> TSharedPtr<FJsonObject>
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("sensor_id"), Attached->GetStringField(TEXT("sensor_id")));
        P->SetObjectField(TEXT("config"), Parse(ConfigJson));
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> Reply = Api->InvokeMethod(TEXT("configure_sensor"), P, Code, Msg);
        if (!Reply.IsValid()) { AddError(FString::Printf(TEXT("configure_sensor failed: %d %s"), Code, *Msg)); }
        return Reply;
    };
    auto Find = [Host](const TCHAR* Name) -> UActorComponent*
    {
        for (UActorComponent* C : Host->GetComponentsByInterface(USensorInterface::StaticClass()))
        {
            if (C->GetName() == Name) { return C; }
        }
        return nullptr;
    };
    // "enabled|subfolder|type" of each DVS output, joined with ";".
    auto DvsOutputs = [](const UDVSSensor* Dvs)
    {
        return FString::JoinBy(Dvs->Outputs, TEXT(";"), [](const FDVSOutputConfig& O)
        {
            return FString::Printf(TEXT("%d|%s|%s"), O.bEnabled ? 1 : 0, *O.Subfolder, *UEnum::GetValueAsString(O.OutputType));
        });
    };
    auto SinksOf = [](ISensorInterface* Sensor)
    {
        return FString::JoinBy(Sensor->GetCommonSettings().Sinks, TEXT(","), [](const FName& N) { return N.ToString(); });
    };

    // attach_sensor: a DVS whose Outputs enable one output that is off by default (binary
    // events), keep a default one switched OFF (the CSV in `raw`), and add a visualization with
    // its image settings; and a two-element sink list.
    const TSharedPtr<FJsonObject> DvsReply = Attach(TEXT("DVSSensor"), TEXT("DvsArrays"), TEXT(R"({
        "Outputs": [
            {"bEnabled": true,  "Subfolder": "events_bin", "OutputType": "EventsBinary"},
            {"bEnabled": false, "Subfolder": "raw",        "OutputType": "EDVSOutputType::EventsCSV"},
            {"Subfolder": "viz", "OutputType": "Visualization", "ImageFormat": "JPG", "Quality": 75}
        ],
        "CommonSettings.Sinks": ["files", "rs_test_array_sink"]
    })"));
    UDVSSensor* Dvs = Cast<UDVSSensor>(Find(TEXT("DvsArrays")));
    if (!DvsReply.IsValid() || !TestNotNull(TEXT("the DVS was attached"), Dvs)) { return false; }
    TestEqual(TEXT("attach: Outputs is the list given, replacing the defaults"), DvsOutputs(Dvs),
        FString(TEXT("1|events_bin|EDVSOutputType::EventsBinary;0|raw|EDVSOutputType::EventsCSV;1|viz|EDVSOutputType::Visualization")));
    if (Dvs->Outputs.Num() == 3)
    {
        TestEqual(TEXT("attach: a nested enum member by name"), UEnum::GetValueAsString(Dvs->Outputs[2].ImageFormat), FString(TEXT("EImageExportFormat::JPG")));
        TestEqual(TEXT("attach: a number member"), Dvs->Outputs[2].Quality, 75);
        TestTrue(TEXT("attach: a member the element does not name keeps the struct's default"), Dvs->Outputs[2].bEnabled && Dvs->Outputs[0].Quality == 90);
    }
    TestEqual(TEXT("attach: CommonSettings.Sinks is the two names given"), SinksOf(Dvs), FString(TEXT("files,rs_test_array_sink")));

    // The same for another sensor's struct array.
    const TSharedPtr<FJsonObject> LidarReply = Attach(TEXT("LiDARSensor"), TEXT("LidarArrays"), TEXT(R"({
        "Outputs": [{"bEnabled": true, "Subfolder": "points", "OutputType": "PointCloudBin"}]
    })"));
    ULiDARSensor* Lidar = Cast<ULiDARSensor>(Find(TEXT("LidarArrays")));
    if (!LidarReply.IsValid() || !TestNotNull(TEXT("the LiDAR was attached"), Lidar)) { return false; }
    TestTrue(TEXT("attach: the LiDAR's Outputs is the one binary output given"),
        Lidar->Outputs.Num() == 1 && Lidar->Outputs[0].bEnabled && Lidar->Outputs[0].Subfolder == TEXT("points")
        && Lidar->Outputs[0].OutputType == ELiDAROutputType::PointCloudBin);

    // configure_sensor: an element that cannot be applied fails the WHOLE path — an unknown enum
    // name, an unknown member, an element that is not an object — and with it the call (strict,
    // testbed 2.1d T3c): the property is as it was, and so is the scalar each call also sets.
    const FString DvsId = DvsReply->GetStringField(TEXT("sensor_id"));
    const FString OutputsBefore = DvsOutputs(Dvs);
    const int32 WidthBefore = Dvs->ImageWidth;
    if (!TestNotEqual(TEXT("precondition: the scalar the bad calls carry would change ImageWidth"), WidthBefore, 320)) { return false; }
    const TCHAR* BadOutputs[] = {
        TEXT(R"({"ImageWidth": 320, "Outputs": [{"bEnabled": true, "Subfolder": "a", "OutputType": "EventsCSV"}, {"Subfolder": "b", "OutputType": "NoSuchType"}]})"),
        TEXT(R"({"ImageWidth": 320, "Outputs": [{"bEnabled": true, "Subfolder": "a", "NoSuchMember": 1}]})"),
        // A member key holding a NUL is no member (UE 5.8's reader keeps a \u0000 in a key; it was read as Subfolder).
        TEXT(R"({"ImageWidth": 320, "Outputs": [{"bEnabled": true, "Subfolder\u0000x": "a"}]})"),
        TEXT(R"({"ImageWidth": 320, "Outputs": [{"bEnabled": true, "Subfolder": "a"}, 7]})"),
        // A value that is not an array for an array property.
        TEXT(R"({"ImageWidth": 320, "Outputs": {"bEnabled": true, "Subfolder": "a"}})"),
        TEXT(R"({"ImageWidth": 320, "Outputs": "events"})"),
    };
    for (const TCHAR* Bad : BadOutputs)
    {
        TestEqual(FString::Printf(TEXT("configure %s: refused, naming the path"), Bad), ConfigureRefusal(Api, DvsId, Bad), FString(TEXT("Outputs")));
        TestEqual(FString::Printf(TEXT("configure %s: the property is unchanged"), Bad), DvsOutputs(Dvs), OutputsBefore);
        TestEqual(FString::Printf(TEXT("configure %s: ...and so is the scalar beside it"), Bad), Dvs->ImageWidth, WidthBefore);
    }
    TestEqual(TEXT("configure: a string is not a sink LIST"),
        ConfigureRefusal(Api, DvsId, TEXT(R"({"ImageWidth": 320, "CommonSettings.Sinks": "files"})")), FString(TEXT("CommonSettings.Sinks")));
    TestEqual(TEXT("...and the sinks are unchanged"), SinksOf(Dvs), FString(TEXT("files,rs_test_array_sink")));
    TestEqual(TEXT("...and ImageWidth"), Dvs->ImageWidth, WidthBefore);
    // A config key holding a NUL is no path: it was read as the path before the NUL (ImageWidth) and applied.
    TestEqual(TEXT("configure: a key with a NUL is no path"),
        ConfigureRefusal(Api, DvsId, TEXT(R"({"ImageWidth\u0000x": 320})")), FString(TEXT("ImageWidth\\u0000x")));
    TestEqual(TEXT("...and ImageWidth is as it was"), Dvs->ImageWidth, WidthBefore);

    // configure_sensor: a valid array replaces again — shorter, and empty.
    const TSharedPtr<FJsonObject> OneOutput = Configure(DvsReply, TEXT(R"({"Outputs": [{"bEnabled": true, "Subfolder": "evt2", "OutputType": "EventsEVT2"}]})"));
    TestTrue(TEXT("configure: a one-element Outputs applies, and the reply has no `skipped`"),
        OneOutput.IsValid() && OneOutput->GetIntegerField(TEXT("applied_count")) == 1 && !OneOutput->HasField(TEXT("skipped")));
    TestEqual(TEXT("configure: Outputs was replaced, not appended to"), DvsOutputs(Dvs), FString(TEXT("1|evt2|EDVSOutputType::EventsEVT2")));
    TestTrue(TEXT("configure: an empty array applies"), Configure(DvsReply, TEXT(R"({"CommonSettings.Sinks": []})")).IsValid());
    TestEqual(TEXT("configure: the sink list is empty"), Dvs->GetCommonSettings().Sinks.Num(), 0);
    return true;
}

// ----------------------------------------------------------------------------
// What an array path is refused for
// ----------------------------------------------------------------------------
//
// Whole-array replacement reaches every TArray reflection can see, coerces what FJsonValue
// coerces, and can change an array a running sensor already built from. Three limits.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSApiConfigArrayRulesTest,
    "RealisticSensors.Api.ConfigArrayRules",
    TestFlags)

bool FRSApiConfigArrayRulesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();   // ConfigureRefusal posts on the wire
    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }

    auto Parse = [this](const TCHAR* Json) -> TSharedPtr<FJsonObject>
    {
        TSharedPtr<FJsonObject> Obj;
        if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(FString(Json)), Obj) || !Obj.IsValid())
        {
            AddError(FString::Printf(TEXT("test JSON does not parse: %s"), Json));
        }
        return Obj;
    };
    // Attach a Manual sensor (not initialized) and return its sensor_id; empty on failure.
    auto Attach = [&](const TCHAR* Type, const TCHAR* Name, const TCHAR* ConfigJson) -> FString
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        P->SetStringField(TEXT("type_name"), Type);
        P->SetStringField(TEXT("name"), Name);
        P->SetStringField(TEXT("control_mode"), TEXT("Manual"));
        P->SetBoolField(TEXT("ensure_controller"), false);
        P->SetObjectField(TEXT("config"), Parse(ConfigJson));
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> Reply = Api->InvokeMethod(TEXT("attach_sensor"), P, Code, Msg);
        if (!Reply.IsValid())   // strict: a path that did not apply refuses the attach (-32004)
        {
            AddError(FString::Printf(TEXT("attach_sensor %s failed: %d %s"), Name, Code, *Msg));
            return FString();
        }
        return Reply->GetStringField(TEXT("sensor_id"));
    };
    auto Find = [Host](const TCHAR* Name) -> UActorComponent*
    {
        for (UActorComponent* C : Host->GetComponentsByInterface(USensorInterface::StaticClass()))
        {
            if (C->GetName() == Name) { return C; }
        }
        return nullptr;
    };
    auto DvsOutputs = [](const UDVSSensor* Dvs)
    {
        return FString::JoinBy(Dvs->Outputs, TEXT(";"), [](const FDVSOutputConfig& O)
        {
            return FString::Printf(TEXT("%d|%s|%s|%d"), O.bEnabled ? 1 : 0, *O.Subfolder, *UEnum::GetValueAsString(O.OutputType), O.Quality);
        });
    };

    // (a) Only an AUTHORED array. The arrays the RPC exists to set pass the rule...
    auto IsAuthoredArray = [](const UStruct* Owner, const TCHAR* Name)
    {
        const FArrayProperty* Prop = CastField<FArrayProperty>(Owner->FindPropertyByName(FName(Name)));
        return Prop && Prop->HasAnyPropertyFlags(CPF_Edit) && !Prop->HasAnyPropertyFlags(CPF_Transient);
    };
    for (const UClass* SensorClass : { UDVSSensor::StaticClass(), UDepthSensor::StaticClass(), UOpticalFlowSensor::StaticClass(),
                                       ULiDARSensor::StaticClass(), USemanticSegmentationSensor::StaticClass(), UThermalSensor::StaticClass() })
    {
        TestTrue(FString::Printf(TEXT("%s.Outputs is an authored array (editable, not transient)"), *SensorClass->GetName()),
            IsAuthoredArray(SensorClass, TEXT("Outputs")));
    }
    TestTrue(TEXT("CommonSettings.Sinks is an authored array"), IsAuthoredArray(FSensorCommonSettings::StaticStruct(), TEXT("Sinks")));
    // ...and one a sensor keeps for itself does not: the cube's face captures, indexed by face.
    TestFalse(TEXT("precondition: the cube's CaptureComponents is not an authored array"),
        IsAuthoredArray(USceneCaptureCubeSensor::StaticClass(), TEXT("CaptureComponents")));
    const FString CubeId = Attach(TEXT("SceneCaptureCubeSensor"), TEXT("CubeRules"), TEXT(R"({"FaceResolution": 64})"));
    if (CubeId.IsEmpty()) { return false; }
    const USceneCaptureCubeSensor* Cube = Cast<USceneCaptureCubeSensor>(Find(TEXT("CubeRules")));
    TestEqual(TEXT("(a) an array the sensor keeps for itself does not apply: the call is refused"),
        ConfigureRefusal(Api, CubeId, TEXT(R"({"FaceResolution": 128, "CaptureComponents": []})")), FString(TEXT("CaptureComponents")));
    TestTrue(TEXT("(a) ...and FaceResolution, beside it, is as it was"), Cube && Cube->FaceResolution == 64);

    // (b) Inside an element the JSON type must fit the member: nothing is coerced.
    const FString DvsId = Attach(TEXT("DVSSensor"), TEXT("DvsRules"),
        TEXT(R"({"Outputs": [{"bEnabled": true, "Subfolder": "events", "OutputType": "EventsCSV", "Quality": 80}]})"));
    UDVSSensor* Dvs = Cast<UDVSSensor>(Find(TEXT("DvsRules")));
    if (DvsId.IsEmpty() || !TestNotNull(TEXT("the DVS was attached"), Dvs)) { return false; }
    const FString OutputsBefore = DvsOutputs(Dvs);
    TestEqual(TEXT("precondition: the attach config set Outputs"), OutputsBefore, FString(TEXT("1|events|EDVSOutputType::EventsCSV|80")));
    const TCHAR* Mistyped[] = {
        TEXT(R"({"ImageWidth": 320, "Outputs": [{"Subfolder": "a", "OutputType": "EventsCSV", "Quality": "abc"}]})"),   // a string for a number
        TEXT(R"({"ImageWidth": 320, "Outputs": [{"Subfolder": "a", "OutputType": "EventsCSV", "bEnabled": "yes"}]})"),  // a string for a bool
        TEXT(R"({"ImageWidth": 320, "Outputs": [{"Subfolder": "a", "OutputType": "EventsCSV", "bEnabled": 1}]})"),      // a number for a bool
        TEXT(R"({"ImageWidth": 320, "Outputs": [{"Subfolder": 5, "OutputType": "EventsCSV"}]})"),                       // a number for a string
        TEXT(R"({"ImageWidth": 320, "Outputs": [{"Subfolder": "a", "OutputType": 1}]})"),                               // a number for an enum
    };
    for (const TCHAR* Bad : Mistyped)
    {
        TestEqual(FString::Printf(TEXT("(b) %s: refused, naming the path"), Bad), ConfigureRefusal(Api, DvsId, Bad), FString(TEXT("Outputs")));
        TestEqual(FString::Printf(TEXT("(b) %s: the property is unchanged"), Bad), DvsOutputs(Dvs), OutputsBefore);
    }
    TestEqual(TEXT("(b) numbers are not sink names"),
        ConfigureRefusal(Api, DvsId, TEXT(R"({"ImageWidth": 320, "CommonSettings.Sinks": [1, 2]})")), FString(TEXT("CommonSettings.Sinks")));
    TestEqual(TEXT("(b) ...and the sink list is unchanged"), Dvs->GetCommonSettings().Sinks.Num(), 1);
    TestNotEqual(TEXT("(b) ...and ImageWidth, which the refused calls also carried"), Dvs->ImageWidth, 320);

    // (c) Only while the sensor is NOT initialized.
    const FString LidarId = Attach(TEXT("LiDARSensor"), TEXT("LidarRules"), TEXT(R"({
        "CommonSettings.bExportConfigMetadata": false, "bShowScanPreview": false,
        "Outputs": [{"bEnabled": true, "Subfolder": "points", "OutputType": "PointCloudBin"}]
    })"));
    ULiDARSensor* Lidar = Cast<ULiDARSensor>(Find(TEXT("LidarRules")));
    if (LidarId.IsEmpty() || !TestNotNull(TEXT("the LiDAR was attached"), Lidar)) { return false; }
    const TCHAR* TwoOutputs = TEXT(R"({"ScanConfig.Channels": 8, "CommonSettings.Sinks": [],
        "Outputs": [{"bEnabled": true, "Subfolder": "points", "OutputType": "PointCloudBin"},
                    {"bEnabled": true, "Subfolder": "csv", "OutputType": "PointCloudCSV"}]})");
    ISensorInterface* LidarLife = Lidar;
    LidarLife->InitializeSensor();
    TestTrue(TEXT("precondition: the LiDAR is initialized"), LidarLife->IsInitialized());
    const int32 ChannelsBefore = Lidar->ScanConfig.Channels;
    if (!TestNotEqual(TEXT("precondition: the call's scalar would change ScanConfig.Channels"), ChannelsBefore, 8)) { return false; }
    TestEqual(TEXT("(c) initialized: both array paths do not apply, so the call is refused"),
        ConfigureRefusal(Api, LidarId, TwoOutputs), FString(TEXT("CommonSettings.Sinks,Outputs")));
    TestTrue(TEXT("(c) ...the arrays are as they were"), Lidar->Outputs.Num() == 1 && Lidar->GetCommonSettings().Sinks.Num() == 1);
    TestEqual(TEXT("(c) ...and so is the scalar"), Lidar->ScanConfig.Channels, ChannelsBefore);
    TestTrue(TEXT("(c) ...and the sensor is still initialized"), LidarLife->IsInitialized());
    LidarLife->ShutdownSensor();
    TestEqual(TEXT("(c) not initialized any more: the same config applies whole"), ConfigureRefusal(Api, LidarId, TwoOutputs), FString(TEXT("<applied>")));
    TestTrue(TEXT("(c) ...and the arrays were replaced"), Lidar->Outputs.Num() == 2 && Lidar->GetCommonSettings().Sinks.Num() == 0);
    TestEqual(TEXT("(c) ...and the scalar set"), Lidar->ScanConfig.Channels, 8);
    return true;
}

// ----------------------------------------------------------------------------
// Segmentation defers its map write only where an owner flushes per tick
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegTickFlushFollowsOwnerTest,
    "RealisticSensors.Segmentation.TickFlushFollowsOwner",
    TestFlags)

bool FRSSegTickFlushFollowsOwnerTest::RunTest(const FString& Parameters)
{
    // HasTickFlush decides "defer the instance-map write to the tick flush" against "write at
    // once". Deferring where nothing flushes would leave the map unwritten.
    RealisticSensorsTests::FControllerFixture Fx;
    if (!TestNotNull(TEXT("precondition: the game world has a sensor world subsystem"),
            Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr)) { return false; }

    USemanticSegmentationSensor* InGame = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    TestTrue(TEXT("game world, default mode (World): the world subsystem flushes it per tick"), InGame->HasTickFlush());
    InGame->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    TestFalse(TEXT("game world, Group (its actor has a controller): written at once"), InGame->HasTickFlush());
    InGame->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    TestFalse(TEXT("game world, Manual: written at once"), InGame->HasTickFlush());

    // A world WITHOUT the sensor world subsystem (not a game world): no owner flushes a World sensor.
    UWorld* EditorWorld = UWorld::CreateWorld(EWorldType::EditorPreview, /*bInformEngineOfWorld*/ false);
    if (TestNotNull(TEXT("precondition: an editor-preview world"), EditorWorld)
        && TestNull(TEXT("precondition: it has no sensor world subsystem"),
               EditorWorld->GetSubsystem<USensorWorldSubsystem>()))
    {
        AActor* Host = EditorWorld->SpawnActor<AActor>();
        USemanticSegmentationSensor* Lone = NewObject<USemanticSegmentationSensor>(Host);
        TestTrue(TEXT("precondition: the sensor is in the editor-preview world"), Lone->GetWorld() == EditorWorld);
        TestFalse(TEXT("no subsystem, default mode (World): nothing flushes it, so it writes at once"), Lone->HasTickFlush());
        Lone->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        TestFalse(TEXT("no subsystem, Group: written at once"), Lone->HasTickFlush());
    }
    if (EditorWorld)
    {
        EditorWorld->DestroyWorld(false);
        RealisticSensorsTests::FreeDestroyedTestWorlds();
    }
    return true;
}

// ----------------------------------------------------------------------------
// sensor_config.json describes the projection the camera renders with
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportCameraProjectionTest,
    "RealisticSensors.Export.CameraConfigDescribesProjection",
    TestFlags)

bool FRSExportCameraProjectionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;

    // 500 x 376, as the golden's RGB camera: a non-square raster, so height and width differ.
    USceneCaptureSensor* Cam = NewObject<USceneCaptureSensor>(Fx.HostActor);
    Cam->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Cam->ImageWidth = 500;
    Cam->ImageHeight = 376;
    Cam->FOVAngle = 40.0f;

    // --- Orthographic: the ortho model, and no pinhole ---
    Cam->ProjectionType = ECameraProjectionMode::Orthographic;
    Cam->OrthoWidth = 450.0f;
    const TSharedPtr<FJsonObject> Ortho450 = ConfigOf(*Cam);
    if (!TestTrue(TEXT("the ortho config parses"), Ortho450.IsValid()))
    {
        return false;
    }
    FString Projection;
    TestTrue(TEXT("ortho: projection is written"), Ortho450->TryGetStringField(TEXT("projection"), Projection));
    TestEqual(TEXT("ortho: projection"), Projection, FString(TEXT("orthographic")));
    TestTrue(TEXT("ortho: intrinsics is present and null (no pinhole from FOVAngle)"), IsNullField(Ortho450, TEXT("intrinsics")));
    TestEqual(TEXT("ortho: ortho_width (cm)"), NumberAt(Ortho450, TEXT("ortho"), TEXT("ortho_width")), 450.0);
    TestEqual(TEXT("ortho: ortho_height = width * H / W (cm)"),
        NumberAt(Ortho450, TEXT("ortho"), TEXT("ortho_height")), 450.0 * 376.0 / 500.0, 1e-9);
    TestEqual(TEXT("ortho: cm_per_pixel = width / W"), NumberAt(Ortho450, TEXT("ortho"), TEXT("cm_per_pixel")), 0.9, 1e-12);
    TestEqual(TEXT("ortho: cx"), NumberAt(Ortho450, TEXT("ortho"), TEXT("cx")), 250.0);
    TestEqual(TEXT("ortho: cy"), NumberAt(Ortho450, TEXT("ortho"), TEXT("cy")), 188.0);

    // The original symptom: the config was identical at OrthoWidth 450 and 400.
    Cam->OrthoWidth = 400.0f;
    TestEqual(TEXT("ortho: a different OrthoWidth is a different config"),
        NumberAt(ConfigOf(*Cam), TEXT("ortho"), TEXT("cm_per_pixel")), 0.8, 1e-12);

    // --- Perspective: the pinhole, and no ortho model ---
    Cam->ProjectionType = ECameraProjectionMode::Perspective;
    const TSharedPtr<FJsonObject> Persp = ConfigOf(*Cam);
    if (!TestTrue(TEXT("the perspective config parses"), Persp.IsValid()))
    {
        return false;
    }
    TestTrue(TEXT("perspective: projection is written"), Persp->TryGetStringField(TEXT("projection"), Projection));
    TestEqual(TEXT("perspective: projection"), Projection, FString(TEXT("perspective")));
    TestTrue(TEXT("perspective: ortho is present and null"), IsNullField(Persp, TEXT("ortho")));
    const double Fx40 = 500.0 / (2.0 * FMath::Tan(FMath::DegreesToRadians(20.0)));
    TestEqual(TEXT("perspective: fx from the horizontal FOV"), NumberAt(Persp, TEXT("intrinsics"), TEXT("fx")), Fx40, 1e-3);
    TestEqual(TEXT("perspective: cx"), NumberAt(Persp, TEXT("intrinsics"), TEXT("cx")), 250.0);
    return true;
}

// ----------------------------------------------------------------------------
// sensor_config.json sensor_type: the bare name; the cube and depth have their own
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportConfigSensorTypeTest,
    "RealisticSensors.Export.ConfigSensorTypeIsTheBareName",
    TestFlags)

bool FRSExportConfigSensorTypeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;

    // `sensor_type` of a config text; "<missing>" when it does not parse or has no such string.
    auto TypeOf = [](const FString& ConfigText)
    {
        TSharedPtr<FJsonObject> Root;
        FString Type = TEXT("<missing>");
        if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(ConfigText), Root) && Root.IsValid())
        {
            Root->TryGetStringField(TEXT("sensor_type"), Type);
        }
        return Type;
    };
    auto ConfigTextOf = [](const ISensorInterface& Sensor)
    {
        FSensorMetadataBuilder Builder;
        Sensor.PopulateConfigMetadata(Builder);
        return Builder.ToJSON();
    };

    // Not initialized: the config is built from properties, nothing renders.
    const USceneCaptureSensor* Flat = NewObject<USceneCaptureSensor>(Fx.HostActor);
    const USceneCaptureCubeSensor* Cube = NewObject<USceneCaptureCubeSensor>(Fx.HostActor);
    const UDepthSensor* Depth = NewObject<UDepthSensor>(Fx.HostActor);
    TestEqual(TEXT("the flat RGB camera writes \"RGBCamera\""), TypeOf(ConfigTextOf(*Flat)), FString(TEXT("RGBCamera")));
    TestEqual(TEXT("the cube writes its own \"RGBCubeCamera\", not the flat camera's"),
        TypeOf(ConfigTextOf(*Cube)), FString(TEXT("RGBCubeCamera")));
    TestEqual(TEXT("depth writes \"DepthCamera\""), TypeOf(ConfigTextOf(*Depth)), FString(TEXT("DepthCamera")));

    // Every other type is its bare name too: the one writer, FSensorMetadataBuilder::SetSensor.
    const TPair<ESensorType, const TCHAR*> Others[] = {
        { ESensorType::DVSCamera, TEXT("DVSCamera") },
        { ESensorType::SemanticCamera, TEXT("SemanticCamera") },
        { ESensorType::OpticalFlowCamera, TEXT("OpticalFlowCamera") },
        { ESensorType::ThermalCamera, TEXT("ThermalCamera") },
        { ESensorType::LiDAR, TEXT("LiDAR") },
        { ESensorType::IMU, TEXT("IMU") },
        { ESensorType::Custom, TEXT("Custom") },
    };
    for (const TPair<ESensorType, const TCHAR*>& Other : Others)
    {
        FSensorMetadataBuilder Builder;
        Builder.SetSensor(TEXT("S"), Other.Key);
        TestEqual(FString::Printf(TEXT("SetSensor writes \"%s\""), Other.Value), TypeOf(Builder.ToJSON()), FString(Other.Value));
    }
    return true;
}

// ----------------------------------------------------------------------------
// sensor_config.json thermal_config: every detector-stage setting, on or off (ADR-0048 decision 13)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportThermalConfigDetectorStagesTest,
    "RealisticSensors.Export.ThermalConfigWritesEveryDetectorStage",
    TestFlags)

bool FRSExportThermalConfigDetectorStagesTest::RunTest(const FString& Parameters)
{
    // The config resolves the environment at the sensor; a world with no climate says so. Not under test here.
    AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
    RealisticSensorsTests::FControllerFixture Fx;

    // The sensor_config.json thermal_config object of a thermal sensor (not initialized: built from properties).
    auto ThermalConfigOf = [](const UThermalSensor& Sensor)
    {
        const TSharedPtr<FJsonObject> Root = ConfigOf(Sensor);
        const TSharedPtr<FJsonObject>* Thermal = nullptr;
        return (Root.IsValid() && Root->TryGetObjectField(TEXT("thermal_config"), Thermal)) ? *Thermal : TSharedPtr<FJsonObject>();
    };
    const TCHAR* const Keys[] = {
        TEXT("netd_c"), TEXT("mtf_enabled"), TEXT("mtf_blur_sigma_pixels"), TEXT("fpn_enabled"), TEXT("fpn_gain_sigma"),
        TEXT("fpn_offset_sigma_c"), TEXT("dead_pixels_enabled"), TEXT("dead_pixel_fraction"), TEXT("dead_pixel_mode"),
        TEXT("fixed_pattern_seed") };

    // Every stage off (the defaults): every key is still written.
    UThermalSensor* Off = NewObject<UThermalSensor>(Fx.HostActor);
    const TSharedPtr<FJsonObject> OffCfg = ThermalConfigOf(*Off);
    if (!TestTrue(TEXT("the default sensor writes a thermal_config object"), OffCfg.IsValid())) { return false; }
    for (const TCHAR* Key : Keys)
    {
        TestTrue(FString::Printf(TEXT("every stage off: thermal_config still holds \"%s\""), Key), OffCfg->HasField(Key));
    }
    bool bOn = true;
    TestTrue(TEXT("default: mtf_enabled false"), OffCfg->TryGetBoolField(TEXT("mtf_enabled"), bOn) && !bOn);
    TestEqual(TEXT("default: dead_pixel_mode is the enum's short name"),
        OffCfg->GetStringField(TEXT("dead_pixel_mode")), FString(TEXT("StuckCold")));

    // Every stage on, every value off its default: each key carries the configured value.
    UThermalSensor* On = NewObject<UThermalSensor>(Fx.HostActor);
    On->Config.NETD_C = 0.05f;
    On->Config.bEnableMTF = true;
    On->Config.MTFBlurSigmaPixels = 1.5f;
    On->Config.bEnableFPN = true;
    On->Config.FPNGainSigma = 0.02f;
    On->Config.FPNOffsetSigmaC = 0.25f;
    On->Config.bEnableDeadPixels = true;
    On->Config.DeadPixelFraction = 0.001f;
    On->Config.DeadPixelMode = EThermalDeadPixelMode::StuckHot;
    On->Config.FixedPatternSeed = 4242;
    const TSharedPtr<FJsonObject> OnCfg = ThermalConfigOf(*On);
    if (!TestTrue(TEXT("the configured sensor writes a thermal_config object"), OnCfg.IsValid())) { return false; }

    auto Bool = [&OnCfg](const TCHAR* Key) { bool B = false; return OnCfg->TryGetBoolField(Key, B) && B; };
    auto Num = [&OnCfg](const TCHAR* Key) { double V = -1.0; OnCfg->TryGetNumberField(Key, V); return V; };
    const double Tol = 1e-6;   // the JSON number is the float widened to double
    TestEqual(TEXT("netd_c"), Num(TEXT("netd_c")), 0.05, Tol);
    TestTrue(TEXT("mtf_enabled"), Bool(TEXT("mtf_enabled")));
    TestEqual(TEXT("mtf_blur_sigma_pixels"), Num(TEXT("mtf_blur_sigma_pixels")), 1.5, Tol);
    TestTrue(TEXT("fpn_enabled"), Bool(TEXT("fpn_enabled")));
    TestEqual(TEXT("fpn_gain_sigma"), Num(TEXT("fpn_gain_sigma")), 0.02, Tol);
    TestEqual(TEXT("fpn_offset_sigma_c"), Num(TEXT("fpn_offset_sigma_c")), 0.25, Tol);
    TestTrue(TEXT("dead_pixels_enabled"), Bool(TEXT("dead_pixels_enabled")));
    TestEqual(TEXT("dead_pixel_fraction"), Num(TEXT("dead_pixel_fraction")), 0.001, Tol);
    TestEqual(TEXT("dead_pixel_mode"), OnCfg->GetStringField(TEXT("dead_pixel_mode")), FString(TEXT("StuckHot")));
    TestEqual(TEXT("fixed_pattern_seed"), Num(TEXT("fixed_pattern_seed")), 4242.0);
    return true;
}

// ----------------------------------------------------------------------------
// Segmentation rescans: the instance stencil and the class survive tag edits
// ----------------------------------------------------------------------------

namespace
{
    /** The class a stencil value reads as in the tables Seg's next frame copies: its world's (RS ADR-0051). */
    int32 PictureClassOf(const USemanticSegmentationSensor& Seg, uint8 Stencil)
    {
        const USensorWorldSubsystem* Recorder = Seg.GetWorld() ? Seg.GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr;
        return Recorder ? Recorder->GetLabelTables().ClassOfStencil[Stencil] : Stencil;
    }

    /** The instance number the world gave Mesh (its record; RS ADR-0051); 0 for none. */
    uint32 WorldInstanceOf(const UMeshComponent* Mesh)
    {
        const USensorWorldSubsystem* Recorder = Mesh->GetWorld() ? Mesh->GetWorld()->GetSubsystem<USensorWorldSubsystem>() : nullptr;
        return Recorder ? Recorder->InstanceIDOfMesh(Mesh) : 0;
    }

    /** A labeled subject (class 7 by a numeric tag — no palette dependency) and an initialized
     *  segmentation sensor with instance output, on the fixture's transient world. */
    struct FSegRig
    {
        AStaticMeshActor* Subject = nullptr;
        UStaticMeshComponent* Mesh = nullptr;
        USemanticSegmentationSensor* Seg = nullptr;
        ISensorInterface* Lifecycle = nullptr;   // public on the interface (the subclass narrows it)
        FString Dir;

        FSegRig(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name)
        {
            Dir = ContractTestDir() / Name;
            IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
            Subject = Fx.World->SpawnActor<AStaticMeshActor>();
            if (!Subject) { return; }
            Subject->Tags.Add(FName(TEXT("RS_Seg=7")));
            Subject->Tags.Add(FName(TEXT("RS_Name=RescanSubject")));
            Mesh = Subject->GetStaticMeshComponent();

            Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
            Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
            Seg->GetCommonSettings().OutputPath = Dir;   // absolute; nothing lands in the recordings root
            Seg->Config.bEnableInstanceOutput = true;
            Seg->ImageWidth = 64;
            Seg->ImageHeight = 64;
            Fx.HostActor->AddInstanceComponent(Seg);
            Seg->RegisterComponent();
            Lifecycle = Seg;
            Lifecycle->InitializeSensor();
        }

        ~FSegRig()
        {
            if (Lifecycle) { Lifecycle->ShutdownSensor(); }
            IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
        }

        void SetClassTag(const TCHAR* Tag)
        {
            Subject->Tags.RemoveAll([](const FName& T) { return T.ToString().StartsWith(TEXT("RS_Seg")); });
            if (Tag) { Subject->Tags.Add(FName(Tag)); }
        }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportCameraShowFlagSettingsTest,
    "RealisticSensors.Export.CameraConfigReportsShowFlagSettings",
    TestFlags)

bool FRSExportCameraShowFlagSettingsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USceneCaptureSensor* Cam = NewObject<USceneCaptureSensor>(Fx.HostActor);
    Cam->GetCommonSettings().ControlMode = ESensorControlMode::Manual;

    // None set: no key at all — every config written before this field keeps its bytes.
    const TSharedPtr<FJsonObject> None = ConfigOf(*Cam);
    if (!TestTrue(TEXT("the config parses"), None.IsValid()))
    {
        return false;
    }
    TestFalse(TEXT("no show flag settings: the key is absent"), None->HasField(TEXT("show_flag_settings")));

    // As authored, in order — the off one and the on one.
    FEngineShowFlagsSetting Landscape;
    Landscape.ShowFlagName = TEXT("Landscape");
    Landscape.Enabled = false;
    FEngineShowFlagsSetting Fog;
    Fog.ShowFlagName = TEXT("Fog");
    Fog.Enabled = true;
    Cam->SetShowFlagSettings({ Landscape, Fog });

    const TSharedPtr<FJsonObject> Two = ConfigOf(*Cam);
    const TArray<TSharedPtr<FJsonValue>>* Settings = nullptr;
    if (!TestTrue(TEXT("two settings: show_flag_settings is an array"),
            Two.IsValid() && Two->TryGetArrayField(TEXT("show_flag_settings"), Settings))
        || !TestEqual(TEXT("two settings: two entries"), Settings->Num(), 2))
    {
        return false;
    }
    const TSharedPtr<FJsonObject> First = (*Settings)[0]->AsObject();
    const TSharedPtr<FJsonObject> Second = (*Settings)[1]->AsObject();
    TestEqual(TEXT("entry 0: show_flag"), First->GetStringField(TEXT("show_flag")), FString(TEXT("Landscape")));
    TestFalse(TEXT("entry 0: enabled"), First->GetBoolField(TEXT("enabled")));
    TestEqual(TEXT("entry 1: show_flag"), Second->GetStringField(TEXT("show_flag")), FString(TEXT("Fog")));
    TestTrue(TEXT("entry 1: enabled"), Second->GetBoolField(TEXT("enabled")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegRescanKeepsInstanceNumberTest,
    "RealisticSensors.Segmentation.RescanKeepsInstanceNumber",
    TestFlags)

bool FRSSegRescanKeepsInstanceNumberTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FSegRig Rig(Fx, TEXT("Rescan"));
    if (!Rig.Subject || !Rig.Seg) { AddError(TEXT("rig setup failed")); return false; }

    // Precondition: registration numbered the mesh; it rests on its class (RS ADR-0052: no number rests in a stencil).
    const uint32 Registered = WorldInstanceOf(Rig.Mesh);
    TestTrue(TEXT("precondition: the subject renders custom depth"), Rig.Mesh->bRenderCustomDepth);
    if (!TestTrue(FString::Printf(TEXT("precondition: registered with an instance number (got %u), resting on class 7"), Registered),
            Registered != 0 && Rig.Mesh->CustomDepthStencilValue == 7 && Rig.Seg->GetInstanceMap().Contains(Registered)))
    {
        return false;
    }

    // The subsystem's per-actor rescan, e.g. after a tag edit on the actor.
    Rig.Seg->RescanActor(Rig.Subject);

    TestEqual(TEXT("after the rescan the actor keeps its instance number"), WorldInstanceOf(Rig.Mesh), Registered);
    TestTrue(TEXT("...and still renders custom depth"), Rig.Mesh->bRenderCustomDepth);
    TestEqual(TEXT("...and its stencil still decodes to class 7"),
        static_cast<int32>(PictureClassOf(*Rig.Seg, static_cast<uint8>(Rig.Mesh->CustomDepthStencilValue))), 7);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegUntagRetagRescanTest,
    "RealisticSensors.Segmentation.UntagRetagRescanKeepsIdentity",
    TestFlags)

bool FRSSegUntagRetagRescanTest::RunTest(const FString& Parameters)
{
    // After untag -> retag the mesh wears the number of its key again (name, class, part class, owner: RS ADR-0052),
    // its first one, recorded as class 7 on the mesh; a later rescan keeps it.
    RealisticSensorsTests::FControllerFixture Fx;
    FSegRig Rig(Fx, TEXT("UntagRetag"));
    if (!Rig.Subject || !Rig.Seg) { AddError(TEXT("rig setup failed")); return false; }
    const uint32 First = WorldInstanceOf(Rig.Mesh);
    if (!TestTrue(FString::Printf(TEXT("precondition: numbered (got %u)"), First), First != 0)) { return false; }

    Rig.SetClassTag(nullptr);
    Rig.Seg->RescanActor(Rig.Subject);
    TestEqual(TEXT("untagged: the mesh has its own stencil back"), Rig.Mesh->CustomDepthStencilValue, 0);
    TestEqual(TEXT("...and wears no number"), WorldInstanceOf(Rig.Mesh), 0u);

    Rig.SetClassTag(TEXT("RS_Seg=7"));
    for (int32 Pass = 0; Pass < 2; ++Pass)   // the retag, then a plain rescan of the active actor
    {
        Rig.Seg->RescanActor(Rig.Subject);
        const TCHAR* When = Pass == 0 ? TEXT("after the retag") : TEXT("after a further rescan");
        const uint32 Instance = WorldInstanceOf(Rig.Mesh);
        TestEqual(FString::Printf(TEXT("%s: the mesh wears its first number again"), When), Instance, First);
        TestEqual(FString::Printf(TEXT("%s: it rests on class 7"), When), Rig.Mesh->CustomDepthStencilValue, 7);
        const FInstanceInfo* Info = Rig.Seg->GetInstanceMap().Find(Instance);
        TestTrue(FString::Printf(TEXT("%s: its record is class 7 on that mesh"), When),
            Info && Info->ClassID == 7 && Info->ComponentName == Rig.Mesh->GetName());
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegRetagActiveToNewClassTest,
    "RealisticSensors.Segmentation.RetagActiveToNewClass",
    TestFlags)

bool FRSSegRetagActiveToNewClassTest::RunTest(const FString& Parameters)
{
    // A registered, ACTIVE actor retagged to another class ends its period
    // ("reclassified") and is registered again under the new class.
    RealisticSensorsTests::FControllerFixture Fx;
    FSegRig Rig(Fx, TEXT("Retag"));
    if (!Rig.Subject || !Rig.Seg) { AddError(TEXT("rig setup failed")); return false; }

    Rig.SetClassTag(TEXT("RS_Seg=9"));
    Rig.Seg->RescanActor(Rig.Subject);

    const uint32* ActorID = Rig.Seg->ActorToActorID.Find(Rig.Subject);
    const FSegActorInfo* Actor = ActorID ? Rig.Seg->ActorMap.Find(*ActorID) : nullptr;
    if (!TestTrue(TEXT("the actor keeps its record"), Actor != nullptr)) { return false; }
    TestTrue(TEXT("...and is active"), Actor->bActive);
    if (TestEqual(TEXT("two periods"), Actor->Periods.Num(), 2))
    {
        TestEqual(TEXT("the first ended as reclassified"),
            Actor->Periods[0].EndReason, FString(TEXT("reclassified")));
    }
    const uint32 Instance = WorldInstanceOf(Rig.Mesh);
    const FInstanceInfo* Info = Rig.Seg->GetInstanceMap().Find(Instance);
    TestTrue(TEXT("the live instance is class 9"), Info && Info->ClassID == 9);
    const uint8 Stencil = static_cast<uint8>(Rig.Mesh->CustomDepthStencilValue);
    TestEqual(TEXT("the stencil decodes to class 9"),
        static_cast<int32>(PictureClassOf(*Rig.Seg, Stencil)), 9);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegInvalidRetagUnlabeledTest,
    "RealisticSensors.Segmentation.InvalidRetagIsUnlabeled",
    TestFlags)

bool FRSSegInvalidRetagUnlabeledTest::RunTest(const FString& Parameters)
{
    // Review follow-up: a retag of an ACTIVE actor to a value that resolves to no class was ignored, the actor still
    // rendering its old class. It is unlabeled: the period ends as such.
    RealisticSensorsTests::FControllerFixture Fx;
    FSegRig Rig(Fx, TEXT("BadRetag"));
    if (!Rig.Subject || !Rig.Seg) { AddError(TEXT("rig setup failed")); return false; }

    Rig.SetClassTag(TEXT("RS_Seg=NoSuchClass"));
    Rig.Seg->RescanActor(Rig.Subject);

    const uint32* ActorID = Rig.Seg->ActorToActorID.Find(Rig.Subject);
    const FSegActorInfo* Actor = ActorID ? Rig.Seg->ActorMap.Find(*ActorID) : nullptr;
    if (!TestTrue(TEXT("the actor keeps its record"), Actor != nullptr)) { return false; }
    TestFalse(TEXT("...closed"), Actor->bActive);
    if (TestEqual(TEXT("one period"), Actor->Periods.Num(), 1))
    {
        TestEqual(TEXT("it ended as unlabeled"),
            Actor->Periods[0].EndReason, FString(TEXT("unlabeled")));
    }
    TestEqual(TEXT("the mesh no longer carries a stencil"), Rig.Mesh->CustomDepthStencilValue, 0);

    // A valid label again: the same actor_id re-opens.
    Rig.SetClassTag(TEXT("RS_Seg=7"));
    Rig.Seg->RescanActor(Rig.Subject);
    Actor = ActorID ? Rig.Seg->ActorMap.Find(*ActorID) : nullptr;
    TestTrue(TEXT("a valid retag re-opens it"), Actor && Actor->bActive && Actor->Periods.Num() == 2);
    TestEqual(TEXT("...as class 7"),
        static_cast<int32>(PictureClassOf(*Rig.Seg, static_cast<uint8>(Rig.Mesh->CustomDepthStencilValue))), 7);
    return true;
}

// ----------------------------------------------------------------------------
// Folder collisions are REFUSED; judged against this session's sensors only
// ----------------------------------------------------------------------------

namespace
{
    AActor* SpawnNamedHost(UWorld* World, const TCHAR* FName_, const TCHAR* RsName)
    {
        FActorSpawnParameters P;
        P.Name = FName(FName_);
        AActor* A = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        if (A && RsName) { A->Tags.Add(FName(*FString::Printf(TEXT("RS_Name=%s"), RsName))); }
        return A;
    }

    UTestSensor* AddWorldTestSensor(USensorWorldSubsystem* WS, AActor* Host, const TCHAR* Name)
    {
        UTestSensor* S = NewObject<UTestSensor>(Host, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::World;
        S->GetCommonSettings().bExportConfigMetadata = false;
        Host->AddInstanceComponent(S);
        S->RegisterComponent();
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    }

    void SetRsName(AActor* A, const TCHAR* RsName)
    {
        A->Tags.RemoveAll([](const FName& T) { return T.ToString().StartsWith(TEXT("RS_Name")); });
        A->Tags.Add(FName(*FString::Printf(TEXT("RS_Name=%s"), RsName)));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportFolderCollisionRefusedTest,
    "RealisticSensors.Export.FolderCollisionRefused",
    TestFlags)

bool FRSExportFolderCollisionRefusedTest::RunTest(const FString& Parameters)
{
    // Owner's rule: folders must NEVER collide. Two hosts carrying one RS_Name value (or one FName
    // in two sublevels) put two sensors on one folder, where they overwrote each other's files
    // with only an Error in the log. The second is now refused for the session, and said so.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }

    AActor* First = SpawnNamedHost(Fx.World, TEXT("CollideHost_A"), TEXT("Collide"));
    AActor* Second = SpawnNamedHost(Fx.World, TEXT("CollideHost_B"), TEXT("Collide"));
    UTestSensor* A = AddWorldTestSensor(WS, First, TEXT("Cam"));
    UTestSensor* B = AddWorldTestSensor(WS, Second, TEXT("Cam"));

    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 2);
    // The refused host is not held, under the name of a host that is: the refusal's Error says so,
    // and the not-held Warning is NOT said beside it (USensorWorldSubsystem::IsHostOfARefusedSensor).
    RealisticSensorsTests::FTextCapture NotHeldSaid(RealisticSensorsTests::NotHeldNameText());
    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("session_name"), TEXT("FolderCollision"));
    P->SetStringField(TEXT("mode"), TEXT("Manual"));
    P->SetStringField(TEXT("output_path"), TEXT("RealisticSensorsTests"));
    int32 Code = 0;
    FString Msg;
    const TSharedPtr<FJsonObject> Reply = Api->InvokeMethod(TEXT("start_recording"), P, Code, Msg);
    if (!TestTrue(FString::Printf(TEXT("the session started (%d %s)"), Code, *Msg), Reply.IsValid())) { return false; }

    const TArray<TSharedPtr<FJsonValue>>* Refused = nullptr;
    const bool bHasField = Reply->TryGetArrayField(TEXT("refused_sensors"), Refused);
    TestTrue(TEXT("start_recording always writes refused_sensors"), bHasField);
    if (bHasField && TestEqual(TEXT("one sensor refused"), Refused->Num(), 1))
    {
        const TSharedPtr<FJsonObject> R = (*Refused)[0]->AsObject();
        FString Id, TakenBy, Folder;
        TestTrue(TEXT("the refused sensor is named"), R.IsValid() && R->TryGetStringField(TEXT("sensor_id"), Id));
        TestEqual(TEXT("...it is the second host's"), Id, FString(TEXT("CollideHost_B::Cam")));
        TestTrue(TEXT("the holder is named"), R.IsValid() && R->TryGetStringField(TEXT("taken_by"), TakenBy));
        TestEqual(TEXT("...the first host's"), TakenBy, FString(TEXT("CollideHost_A::Cam")));
        TestTrue(TEXT("the folder is given"), R.IsValid() && R->TryGetStringField(TEXT("folder"), Folder)
            && Folder.EndsWith(TEXT("Collide/Cam")));
    }
    TestTrue(TEXT("the holder was initialized"), A->IsInitialized());
    TestFalse(TEXT("the refused sensor was not"), B->IsInitialized());
    TestTrue(TEXT("the refusal is queryable"), WS->FindSessionFolderRefusal(B) != nullptr);
    TestEqual(TEXT("no not-held Warning beside the refusal"), NotHeldSaid.Num(), 0);

    // A sensor that registers MID-session onto the taken folder is refused the same way.
    AActor* Third = SpawnNamedHost(Fx.World, TEXT("CollideHost_C"), TEXT("Collide"));
    UTestSensor* C = AddWorldTestSensor(WS, Third, TEXT("Cam"));
    TestFalse(TEXT("mid-session: refused, not initialized"), C->IsInitialized());
    TestTrue(TEXT("mid-session: queryable (the attach reply reads it)"), WS->FindSessionFolderRefusal(C) != nullptr);

    int64 Frame = 0;
    TArray<FSensorCaptureReport> Report;
    bool bFlushed = false;
    double FlushMs = 0.0;
    FString Error;
    TestTrue(TEXT("a capture ran"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));
    TestEqual(TEXT("the holder captured"), A->CaptureCount, 1);
    TestEqual(TEXT("the refused sensors did not"), B->CaptureCount + C->CaptureCount, 0);

    // A refused sensor that leaves (detach) is no longer reported.
    WS->UnregisterSensor(TScriptInterface<ISensorInterface>(C));
    TestTrue(TEXT("an unregistered sensor's refusal is dropped"), WS->FindSessionFolderRefusal(C) == nullptr);
    TestEqual(TEXT("...the others stay"), WS->GetSessionFolderRefusals().Num(), 1);

    WS->StopRecording();
    IFileManager::Get().DeleteDirectory(
        *FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), TEXT("FolderCollision")),
        /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportReusedSessionNameTest,
    "RealisticSensors.Export.ReusedSessionNameNoFalseCollision",
    TestFlags)

bool FRSExportReusedSessionNameTest::RunTest(const FString& Parameters)
{
    // Two hosts swap RS_Name values between two sessions of ONE name. The first sensor assigned in
    // the second session takes a folder the other sensor held LAST session — its OutputPath still
    // says so until it is reassigned a moment later. That is not a collision.
    // The render's data now holds two objects under each name, in one root: the name ledger calls
    // that a clash (owner's decision 2026-10-19, Q-E) — one Error per name, nothing refused.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 2);

    AActor* H1 = SpawnNamedHost(Fx.World, TEXT("SwapHost_1"), TEXT("Alpha"));
    AActor* H2 = SpawnNamedHost(Fx.World, TEXT("SwapHost_2"), TEXT("Beta"));
    UTestSensor* A = AddWorldTestSensor(WS, H1, TEXT("Cam"));
    UTestSensor* B = AddWorldTestSensor(WS, H2, TEXT("Cam"));
    auto HostFolder = [](UTestSensor* S) { return FPaths::GetCleanFilename(FPaths::GetPath(S->GetExportBasePath())); };

    TestTrue(TEXT("session 1 started"), WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("ReusedName"), TEXT("RealisticSensorsTests")));
    TestEqual(TEXT("session 1: A under Alpha"), HostFolder(A), FString(TEXT("Alpha")));
    TestEqual(TEXT("session 1: B under Beta"), HostFolder(B), FString(TEXT("Beta")));
    WS->StopRecording();

    SetRsName(H1, TEXT("Beta"));
    SetRsName(H2, TEXT("Alpha"));
    TestTrue(TEXT("session 2 started"), WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("ReusedName"), TEXT("RealisticSensorsTests")));
    TestEqual(TEXT("session 2: nothing refused"), WS->GetSessionFolderRefusals().Num(), 0);
    TestEqual(TEXT("session 2: A under Beta"), HostFolder(A), FString(TEXT("Beta")));
    TestEqual(TEXT("session 2: B under Alpha"), HostFolder(B), FString(TEXT("Alpha")));
    TestTrue(TEXT("session 2: both recorded"), A->IsInitialized() && B->IsInitialized());
    WS->StopRecording();

    IFileManager::Get().DeleteDirectory(
        *FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), TEXT("ReusedName")),
        /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ----------------------------------------------------------------------------
// An unsafe RS_Name is refused, never renamed in silence
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportUnsafeRsNameTest,
    "RealisticSensors.Export.UnsafeRsNameRefused",
    TestFlags)

bool FRSExportUnsafeRsNameTest::RunTest(const FString& Parameters)
{
    // RS_Name was sanitized for the folder but used RAW for selection and the thermal level key,
    // so "Truck 1" exported as Truck_1 while a client addressed it as "Truck 1": one actor, two
    // names. A value that is not a safe folder name is refused where tags are read (identity
    // falls back to the FName, with an Error) and where they are written (set_actor_tags).
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }

    // One Error per actor read (warned once per actor), one per refused set_actor_tags call.
    AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 4 + 3);
    const TCHAR* BadTags[] = { TEXT("RS_Name=Truck 1"), TEXT("RS_Name:Vehicle:run1"), TEXT("RS_Name=a/b"), TEXT("RS_Name=CON") };
    for (int32 i = 0; i < UE_ARRAY_COUNT(BadTags); ++i)
    {
        const TCHAR* Bad = BadTags[i];
        AActor* A = SpawnNamedHost(Fx.World, *FString::Printf(TEXT("UnsafeHost_%d"), i), nullptr);
        A->Tags.Add(FName(Bad));
        FString Name;
        TestFalse(FString::Printf(TEXT("'%s' is not identity"), Bad), FSensorExportUtils::GetRsActorName(A, Name));
        TestEqual(FString::Printf(TEXT("'%s': the actor exports under its FName"), Bad),
            FRsNameRegistry::NameForLookup(A), A->GetName());
    }

    AActor* Target = SpawnNamedHost(Fx.World, TEXT("TagTarget"), TEXT("Good"));
    for (const TCHAR* Mode : { TEXT("set"), TEXT("merge"), TEXT("replace") })
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Target->GetName());
        P->SetStringField(TEXT("mode"), Mode);
        P->SetArrayField(TEXT("tags"), { MakeShared<FJsonValueString>(TEXT("RS_Name=bad name")) });
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("set_actor_tags"), P, Code, Msg);
        TestFalse(FString::Printf(TEXT("[%s] set_actor_tags refuses an unsafe RS_Name"), Mode), R.IsValid());
        TestEqual(FString::Printf(TEXT("[%s] ...as invalid params"), Mode), Code, -32602);
        TestTrue(FString::Printf(TEXT("[%s] ...saying why (got: %s)"), Mode, *Msg), Msg.Contains(TEXT("not a safe folder name")));
        TestTrue(FString::Printf(TEXT("[%s] ...and changes nothing"), Mode), Target->Tags.Contains(FName(TEXT("RS_Name=Good"))));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportRefusedWhileInitializedTest,
    "RealisticSensors.Export.RefusedWhileAlreadyInitialized",
    TestFlags)

bool FRSExportRefusedWhileInitializedTest::RunTest(const FString& Parameters)
{
    // Initialized by session 1 under its own folder; session 2 gives its host the other host's
    // RS_Name, so its folder is taken: it stays initialized (nothing shuts it down) but must not
    // be captured, opened or closed by session 2 — and session 2 reports it.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    AActor* H1 = SpawnNamedHost(Fx.World, TEXT("InitHost_1"), TEXT("InitOne"));
    AActor* H2 = SpawnNamedHost(Fx.World, TEXT("InitHost_2"), TEXT("InitTwo"));
    UTestSensor* A = AddWorldTestSensor(WS, H1, TEXT("Cam"));
    UTestSensor* B = AddWorldTestSensor(WS, H2, TEXT("Cam"));
    TestTrue(TEXT("session 1 started"), WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("RefusedInit1"), TEXT("RealisticSensorsTests")));
    TestTrue(TEXT("session 1: both initialized"), A->IsInitialized() && B->IsInitialized());
    WS->StopRecording();

    SetRsName(H2, TEXT("InitOne"));
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    // The refused host is not held, under the name of a host that is: the refusal's Error says so,
    // and the not-held Warning is NOT said beside it (USensorWorldSubsystem::IsHostOfARefusedSensor).
    RealisticSensorsTests::FTextCapture NotHeldSaid(RealisticSensorsTests::NotHeldNameText());
    TestTrue(TEXT("session 2 started"), WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("RefusedInit2"), TEXT("RealisticSensorsTests")));
    TestTrue(TEXT("session 2 reports it"), WS->FindSessionFolderRefusal(B) != nullptr);
    TestEqual(TEXT("no not-held Warning beside the refusal"), NotHeldSaid.Num(), 0);
    TestTrue(TEXT("...it is still initialized from session 1"), B->IsInitialized());
    const int32 BCaptures = B->CaptureCount;
    int64 Frame = 0;
    TArray<FSensorCaptureReport> Report;
    bool bFlushed = false;
    double FlushMs = 0.0;
    FString Error;
    TestTrue(TEXT("a capture ran"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));
    TestEqual(TEXT("the holder captured"), A->CaptureCount, 1);
    TestEqual(TEXT("the refused, initialized sensor was not captured"), B->CaptureCount, BCaptures);
    TestFalse(TEXT("...nor listed in the capture report"),
        Report.ContainsByPredicate([B](const FSensorCaptureReport& R) { return R.SensorObject.Get() == B; }));
    WS->StopRecording();
    for (const TCHAR* Dir : { TEXT("RefusedInit1"), TEXT("RefusedInit2") })
    {
        IFileManager::Get().DeleteDirectory(*FPaths::Combine(
            FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), Dir), false, true);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegNoRsNameTagTest,
    "RealisticSensors.Segmentation.RegistrationAddsNoRsNameTag",
    TestFlags)

bool FRSSegNoRsNameTagTest::RunTest(const FString& Parameters)
{
    // Registration auto-tracks a movable actor (RS_Track) and adds NO RS_Name tag. An untagged
    // actor is exported under its FName as it is; a `RS_Name:<FName>` stamp changed no name and
    // made an actor nobody named read as named.
    RealisticSensorsTests::FControllerFixture Fx;
    FSegRig Rig(Fx, TEXT("NoNameTag"));
    if (!Rig.Subject || !Rig.Seg) { AddError(TEXT("rig setup failed")); return false; }
    auto NameTags = [&Rig]()
    {
        return FSensorExportUtils::ReadRsNameTags(Rig.Subject, ERsNameTagRead::AllTags).TagCount;
    };
    Rig.Mesh->SetMobility(EComponentMobility::Movable);

    // An UNTAGGED movable actor, registered three times over.
    Rig.Subject->Tags.RemoveAll([](const FName& T) { return T.ToString().StartsWith(TEXT("RS_Name")); });
    Rig.Subject->Tags.RemoveAll([](const FName& T) { return T.ToString().Equals(TEXT("RS_Track"), ESearchCase::IgnoreCase); });
    for (int32 i = 0; i < 3; ++i) { Rig.Seg->Rescan(); }
    TArray<AActor*> Registered;
    Rig.Seg->GetRegisteredActors(Registered);
    TestTrue(TEXT("precondition: the sensor registered the actor and auto-tracked it"),
        Registered.Contains(Rig.Subject) && Rig.Subject->Tags.Contains(FName(TEXT("RS_Track"))));
    TestEqual(TEXT("an untagged actor carries no RS_Name tag after registration"), NameTags(), 0);
    TestEqual(TEXT("...and is exported under its FName, as before"), FRsNameRegistry::NameForLookup(Rig.Subject), Rig.Subject->GetName());

    // One whose RS_Name is refused: nothing is added beside it either.
    AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 0);
    Rig.Subject->Tags.Add(FName(TEXT("RS_Name=bad name")));
    for (int32 i = 0; i < 3; ++i) { Rig.Seg->Rescan(); }
    TestEqual(TEXT("still exactly the one RS_Name tag the actor was given"), NameTags(), 1);
    return true;
}

// ----------------------------------------------------------------------------
// The reader decides what the resolver decides, and says nothing
// ----------------------------------------------------------------------------

namespace
{
    /** An actor with a movable root. NameTag: a whole tag ("RS_Name=Dup"), or null for none. */
    AActor* SpawnNamed(UWorld* World, const TCHAR* ActorName, const TCHAR* NameTag, bool bTracked)
    {
        FActorSpawnParameters P;
        P.Name = FName(ActorName);
        AActor* A = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        USceneComponent* Root = NewObject<USceneComponent>(A, TEXT("Root"));
        Root->SetMobility(EComponentMobility::Movable);
        A->SetRootComponent(Root);
        A->AddInstanceComponent(Root);
        Root->RegisterComponent();
        if (NameTag) { A->Tags.Add(FName(NameTag)); }
        if (bTracked) { A->Tags.Add(FName(TEXT("RS_Track"))); }
        return A;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSRsNameReaderTest,
    "RealisticSensors.Export.RsNameReaderAgreesWithResolver", TestFlags)

bool FRSRsNameReaderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;

    // What each fixture MUST read as, written out here — not taken from either function.
    struct FCase
    {
        const TCHAR* What;
        TArray<const TCHAR*> Tags;
        ERsNameTagStatus Status;
        const TCHAR* Name;      // Valid: the name
        const TCHAR* Refused;   // Unsafe: the refused value
        TArray<const TCHAR*> Values;
    };
    const TArray<FCase> Cases = {
        { TEXT("no tag"),                 { TEXT("RS_Track"), TEXT("RS_Seg=7") },             ERsNameTagStatus::None,      TEXT(""),       TEXT(""),         {} },
        { TEXT("valid, ':'"),             { TEXT("RS_Name:Drone") },                           ERsNameTagStatus::Valid,     TEXT("Drone"),  TEXT(""),         { TEXT("Drone") } },
        { TEXT("valid, '=', key case"),   { TEXT("rs_name= Drone ") },                         ERsNameTagStatus::Valid,     TEXT("Drone"),  TEXT(""),         { TEXT("Drone") } },
        { TEXT("empty then valid"),       { TEXT("RS_Name="), TEXT("RS_Name=Second") },        ERsNameTagStatus::Valid,     TEXT("Second"), TEXT(""),         { TEXT(""), TEXT("Second") } },
        { TEXT("unsafe"),                 { TEXT("RS_Name=Truck 1") },                         ERsNameTagStatus::Unsafe,    TEXT(""),       TEXT("Truck 1"),  { TEXT("Truck 1") } },
        { TEXT("unsafe then valid"),      { TEXT("RS_Name=a/b"), TEXT("RS_Name=Good") },       ERsNameTagStatus::Unsafe,    TEXT(""),       TEXT("a/b"),      { TEXT("a/b"), TEXT("Good") } },
        { TEXT("valid then unsafe"),      { TEXT("RS_Name=Good"), TEXT("RS_Name=bad name") },  ERsNameTagStatus::Valid,     TEXT("Good"),   TEXT(""),         { TEXT("Good"), TEXT("bad name") } },
        { TEXT("malformed only"),         { TEXT("RS_Name"), TEXT("RS_Name =X"), TEXT("RS_Name:") }, ERsNameTagStatus::Malformed, TEXT(""), TEXT(""),         { TEXT(""), TEXT(""), TEXT("") } },
        { TEXT("malformed then valid"),   { TEXT("RS_NameX"), TEXT("RS_Name=Late") },          ERsNameTagStatus::Valid,     TEXT("Late"),   TEXT(""),         { TEXT(""), TEXT("Late") } },
        { TEXT("two valid"),              { TEXT("RS_Name=First"), TEXT("RS_Name:Second") },   ERsNameTagStatus::Valid,     TEXT("First"),  TEXT(""),         { TEXT("First"), TEXT("Second") } },
        { TEXT("malformed then unsafe"),  { TEXT("RS_Name"), TEXT("RS_Name=bad name") },       ERsNameTagStatus::Unsafe,    TEXT(""),       TEXT("bad name"), { TEXT(""), TEXT("bad name") } },
        { TEXT("valid then malformed"),   { TEXT("RS_Name=Good"), TEXT("RS_Name=") },          ERsNameTagStatus::Valid,     TEXT("Good"),   TEXT(""),         { TEXT("Good"), TEXT("") } },
    };

    /** Every line that mentions RS_Name while in scope, whatever its verbosity. */
    struct FNameLineCapture : public FOutputDevice
    {
        FNameLineCapture() { GLog->AddOutputDevice(this); }
        virtual ~FNameLineCapture() override { GLog->RemoveOutputDevice(this); }
        virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
        {
            if (FCString::Strstr(V, TEXT("RS_Name"))) { FScopeLock Guard(&Lock); Lines.Add(V); }
        }
        FCriticalSection Lock;
        TArray<FString> Lines;
    };

    TArray<AActor*> Actors;
    for (int32 i = 0; i < Cases.Num(); ++i)
    {
        AActor* A = SpawnNamed(Fx.World, *FString::Printf(TEXT("ReaderCase_%d"), i), nullptr, /*bTracked*/ false);
        for (const TCHAR* Tag : Cases[i].Tags) { A->Tags.Add(FName(Tag)); }
        Actors.Add(A);
    }

    // The reader first, twice per actor, with nothing declared as expected: it logs nothing and
    // remembers nothing (the resolver below still gets to say each thing once).
    {
        FNameLineCapture Quiet;
        for (int32 i = 0; i < Cases.Num(); ++i)
        {
            const FCase& C = Cases[i];
            for (int32 Pass = 0; Pass < 2; ++Pass)
            {
                // Every tag: the decision, and what each RS_Name tag says.
                const FRsNameTags Read = FSensorExportUtils::ReadRsNameTags(Actors[i], ERsNameTagRead::AllTags);
                TestTrue(FString::Printf(TEXT("[%s] status"), C.What), Read.Status == C.Status);
                TestEqual(FString::Printf(TEXT("[%s] name"), C.What), Read.Name, FString(C.Name));
                TestEqual(FString::Printf(TEXT("[%s] refused value"), C.What), Read.RefusedValue, FString(C.Refused));
                TestEqual(FString::Printf(TEXT("[%s] tag count"), C.What), Read.TagCount, C.Values.Num());
                TArray<FString> Expected;
                for (const TCHAR* V : C.Values) { Expected.Add(V); }
                TestTrue(FString::Printf(TEXT("[%s] values in tag order (got: %s)"), C.What, *FString::Join(Read.Values, TEXT("|"))),
                    Read.Values == Expected);

                // Up to the decision (what the resolver reads, per frame): the same decision, and
                // the two fields only the full read fills left as they were made.
                const FRsNameTags Short = FSensorExportUtils::ReadRsNameTags(Actors[i], ERsNameTagRead::Decision);
                TestTrue(FString::Printf(TEXT("[%s] decision depth: status"), C.What), Short.Status == C.Status);
                TestEqual(FString::Printf(TEXT("[%s] decision depth: name"), C.What), Short.Name, FString(C.Name));
                TestEqual(FString::Printf(TEXT("[%s] decision depth: refused value"), C.What), Short.RefusedValue, FString(C.Refused));
                TestTrue(FString::Printf(TEXT("[%s] decision depth: no count, no values"), C.What),
                    Short.TagCount == 0 && Short.Values.Num() == 0);
            }
        }
        for (const ERsNameTagRead Depth : { ERsNameTagRead::Decision, ERsNameTagRead::AllTags })
        {
            TestEqual(TEXT("a null actor reads as None"), static_cast<int32>(FSensorExportUtils::ReadRsNameTags(nullptr, Depth).Status),
                static_cast<int32>(ERsNameTagStatus::None));
        }
        TestEqual(FString::Printf(TEXT("the reader logs nothing (got: %s)"), *FString::Join(Quiet.Lines, TEXT(" | "))), Quiet.Lines.Num(), 0);
    }

    // The resolver, and the two names built on it: the same decision, plus its report — an Error
    // per unsafe actor, a Warning per malformed one, once each however often it is asked.
    AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 3);
    AddExpectedMessagePlain(TEXT("carries a malformed RS_Name tag"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FNameLineCapture Said;
    for (int32 i = 0; i < Cases.Num(); ++i)
    {
        const FCase& C = Cases[i];
        const AActor* A = Actors[i];
        const bool bValid = C.Status == ERsNameTagStatus::Valid;
        for (int32 Pass = 0; Pass < 2; ++Pass)
        {
            FString Resolved = TEXT("<untouched>");
            TestEqual(FString::Printf(TEXT("[%s] GetRsActorName's verdict"), C.What), FSensorExportUtils::GetRsActorName(A, Resolved), bValid);
            TestEqual(FString::Printf(TEXT("[%s] GetRsActorName's name"), C.What), Resolved, bValid ? FString(C.Name) : FString(TEXT("<untouched>")));
            TestEqual(FString::Printf(TEXT("[%s] NameForLookup"), C.What), FRsNameRegistry::NameForLookup(A),
                bValid ? FString(C.Name) : A->GetName());
            TestEqual(FString::Printf(TEXT("[%s] MakeActorKeyName"), C.What), RS::Thermal::MakeActorKeyName(A).ToString(),
                bValid ? FString(C.Name) : A->GetName());
        }
    }
    TestEqual(FString::Printf(TEXT("the resolver said four things, once each (got: %s)"), *FString::Join(Said.Lines, TEXT(" | "))),
        Said.Lines.Num(), 4);
    return true;
}

// ----------------------------------------------------------------------------
// MetadataNonFiniteIsNull (testbed 2.1i, the owner's decision 2026-11-01): a metadata number that
// is NaN, +inf or -inf is written as `null`, pretty and condensed alike. It was written as bare
// `nan` / `inf` (the engine's `%g`), which Python's json rejects, so one bad number made the whole
// frame's metadata unreadable — `t_ground_reflected_c` did, once the equilibrium returned NaN.
// Every finite number and the layout are the engine's, byte for byte.
// RED (2026-11-01, before RS::Json::Serialize): the text carried `nan` and did not parse.
// ----------------------------------------------------------------------------
namespace
{
    /** The first bare word outside a string literal that JSON does not have (anything but true, false
     *  and null), or empty. `nan` and `inf` are what the engine's `%g` writes for a non-finite number;
     *  Python's json rejects them, while the ENGINE's reader takes them (measured: it parsed them), so
     *  a parse by the engine proves nothing about a client. */
    FString FirstNonJsonWord(const FString& Text)
    {
        bool bInString = false;
        for (int32 i = 0; i < Text.Len(); ++i)
        {
            const TCHAR C = Text[i];
            if (bInString)
            {
                if (C == TEXT('\\')) { ++i; }
                else if (C == TEXT('"')) { bInString = false; }
                continue;
            }
            if (C == TEXT('"')) { bInString = true; continue; }
            if (FChar::IsAlpha(C))
            {
                int32 j = i;
                while (j < Text.Len() && FChar::IsAlpha(Text[j])) { ++j; }
                const FString Word = Text.Mid(i, j - i);
                // An exponent (1e+300) is a letter inside a number: skip it with the number.
                const bool bExponent = (Word == TEXT("e") || Word == TEXT("E")) && i > 0 && FChar::IsDigit(Text[i - 1]);
                if (!bExponent && Word != TEXT("true") && Word != TEXT("false") && Word != TEXT("null")) { return Word; }
                i = j - 1;
            }
        }
        return FString();
    }

    /** Read JSON text and say whether it holds what a non-finite-is-null writer must produce: no word
     *  a client's parser refuses (FirstNonJsonWord), and, read back and re-written by the ENGINE's own
     *  writer — the stock print policy, the same layout — the same text byte for byte, so every finite
     *  number and all the layout are exactly what the engine writes. */
    bool ParsesAndMatchesEngineText(FAutomationTestBase& Test, const TCHAR* What, const FString& Text, bool bCondensed,
                                    TSharedPtr<FJsonObject>& OutObject)
    {
        const FString Bad = FirstNonJsonWord(Text);
        Test.TestTrue(FString::Printf(TEXT("%s: no word outside a string that JSON does not have (found '%s')"), What, *Bad),
                      Bad.IsEmpty());
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
        if (!Test.TestTrue(FString::Printf(TEXT("%s: the text parses:\n%s"), What, *Text),
                           FJsonSerializer::Deserialize(Reader, OutObject) && OutObject.IsValid()))
        {
            return false;
        }
        FString Engine;
        if (bCondensed)
        {
            const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> W =
                TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Engine);
            FJsonSerializer::Serialize(OutObject.ToSharedRef(), W);
        }
        else
        {
            const TSharedRef<TJsonWriter<>> W = TJsonWriterFactory<>::Create(&Engine);
            FJsonSerializer::Serialize(OutObject.ToSharedRef(), W);
        }
        return Test.TestEqual(FString::Printf(TEXT("%s: byte for byte the engine's text for the same values"), What), Text, Engine);
    }

    // IsNullField: the one near the top of this file.
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSExportMetadataNonFiniteIsNullTest,
    "RealisticSensors.Export.MetadataNonFiniteIsNull",
    TestFlags)
bool FRSExportMetadataNonFiniteIsNullTest::RunTest(const FString& Parameters)
{
    FSensorMetadataBuilder Builder;
    Builder.SetSensor(TEXT("ThermalProbe"), ESensorType::ThermalCamera);
    Builder.SetCaptureTime(7, 1000, 2000);
    Builder.SetPose(FVector(1.0, 2.0, 3.0), FRotator(10.0, 20.0, 30.0));
    Builder.AddCustomField(TEXT("t_ground_reflected_c"), std::numeric_limits<double>::quiet_NaN());
    Builder.AddCustomField(TEXT("plus_inf"), std::numeric_limits<double>::infinity());
    Builder.AddCustomField(TEXT("minus_inf"), -std::numeric_limits<double>::infinity());
    Builder.AddCustomField(TEXT("tenth"), 0.1);
    Builder.AddCustomArray(TEXT("floats"), TArray<float>{ std::numeric_limits<float>::quiet_NaN(), 1.25f,
                                                           -std::numeric_limits<float>::infinity() });

    for (const bool bPretty : { true, false })
    {
        const TCHAR* Style = bPretty ? TEXT("pretty") : TEXT("condensed");
        const FString Text = Builder.ToJSON(bPretty);
        TSharedPtr<FJsonObject> Obj;
        if (!ParsesAndMatchesEngineText(*this, Style, Text, /*bCondensed*/ !bPretty, Obj)) { continue; }

        // The custom fields' home in the record is the builder's; find each wherever it sits.
        TSharedPtr<FJsonObject> Holder = Obj;
        if (!Obj->HasField(TEXT("t_ground_reflected_c")))
        {
            // NOTE: Values' keys are UE::TSharedString in 5.8, so a `const TPair<FString, ...>&` loop variable binds
            // to a temporary copy: clang's -Wrange-loop-construct, an error on a Linux -Werror build. MSVC is silent.
            for (const auto& Member : Obj->Values)
            {
                const TSharedPtr<FJsonObject>* Sub = nullptr;
                if (Member.Value->TryGetObject(Sub) && (*Sub)->HasField(TEXT("t_ground_reflected_c"))) { Holder = *Sub; }
            }
        }
        TestTrue(FString::Printf(TEXT("%s: NaN is null"), Style), IsNullField(Holder, TEXT("t_ground_reflected_c")));
        TestTrue(FString::Printf(TEXT("%s: +inf is null"), Style), IsNullField(Holder, TEXT("plus_inf")));
        TestTrue(FString::Printf(TEXT("%s: -inf is null"), Style), IsNullField(Holder, TEXT("minus_inf")));
        TestTrue(FString::Printf(TEXT("%s: 0.1 reads back exactly"), Style),
                 Holder->HasTypedField<EJson::Number>(TEXT("tenth")) && Holder->GetNumberField(TEXT("tenth")) == 0.1);
        const TArray<TSharedPtr<FJsonValue>>* Floats = nullptr;
        TestTrue(FString::Printf(TEXT("%s: array elements: NaN and -inf null, 1.25 stays"), Style),
            Holder->TryGetArrayField(TEXT("floats"), Floats) && Floats->Num() == 3 && (*Floats)[0]->IsNull()
            && (*Floats)[1]->AsNumber() == 1.25 && (*Floats)[2]->IsNull());
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
