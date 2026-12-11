// SensorApiConfigPathTests.cpp — a sensor's config, set by RPC, never names a place on disk outside the output roots
// (testbed 2.3 step 1, fix round; the fresh review's finding 1).
//
// attach_sensor's and configure_sensor's `config` set reflected properties by path, and some of those properties are
// paths: FSensorCommonSettings::OutputPath (absolute used as it is, so `\\host\share` reached an SMB share), every
// output's Subfolder and the common MetadataSubfolder (joined onto the sensor's folder unchecked, so `../../x` climbed
// out of it), and the DVS's CustomTraversalFilePath (an FFilePath the sensor READS). An RPC caller's output folders are
// set by start_recording's / attach_controller's output_path, which are confined to USensorApiSubsystem::OutputRoots;
// these keys went around that.
//
// RpcRefusals: on the wire. OutputPath and any FFilePath / FDirectoryPath (or a member of one) are refused outright
// (-32602 config_key_not_settable, field config.<key>); a Subfolder or MetadataSubfolder must be empty or plain folder
// names joined by '/' or '\' (-32602 param_invalid otherwise), at the end of a path and inside an array element alike.
// A refused configure_sensor leaves the sensor as it was; a refused attach_sensor attaches nothing.
//
// EveryPathPropertyHandled: the guard that stops the next path property slipping through. It walks every class
// attach_sensor can make and configure_sensor can reach that is a sensor or RS's own (a native USceneComponent
// that implements USensorInterface or lives in a /Script/RealisticSensors* package), every reflected property
// under it the config walk can reach — through nested structs and array elements, inherited ones included — and
// fails on a string, name, FFilePath or FDirectoryPath property (or an array of them) whose name says Path,
// Folder, Dir or File unless USensorApiSubsystem::RpcPathRule handles it or it is on the commented allow-list
// below, of properties that do not name a place on disk.
#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "CameraSensors/SceneCaptureSensor.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Core/SensorCoreTypes.h"
#include "Core/SensorInterface.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags ConfigPathTestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** One call on the wire; the params as a JSON object, so paths keep their backslashes. */
    RealisticSensorsTests::FRpcReply CallRpc(USensorApiSubsystem* Api, const TCHAR* Method, const TSharedRef<FJsonObject>& Params)
    {
        TSharedRef<FJsonObject> Env = MakeShared<FJsonObject>();
        Env->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
        Env->SetNumberField(TEXT("id"), 1);
        Env->SetStringField(TEXT("method"), Method);
        Env->SetObjectField(TEXT("params"), Params);
        FString Text;
        const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
        FJsonSerializer::Serialize(Env, Writer);
        return RealisticSensorsTests::PostRpc(Api, Text);
    }

    /** What a call came back with: "<applied>", or "<code> <reason> <field>". */
    FString Outcome(const RealisticSensorsTests::FRpcReply& R)
    {
        if (R.Body.IsValid() && R.Body->HasField(TEXT("result"))) { return TEXT("<applied>"); }
        return FString::Printf(TEXT("%d %s %s"), R.ErrorCode(), *R.ErrorDataString(TEXT("reason")), *R.ErrorDataString(TEXT("field")));
    }

    TSharedRef<FJsonObject> OneKey(const TCHAR* Key, const FString& Value)
    {
        TSharedRef<FJsonObject> Config = MakeShared<FJsonObject>();
        Config->SetStringField(Key, Value);
        return Config;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiAttachWithARemovedSegmentationSettingIsRefusedTest,
    "RealisticSensors.Api.AttachWithARemovedSegmentationSettingIsRefused",
    ConfigPathTestFlags)
bool FRsApiAttachWithARemovedSegmentationSettingIsRefusedTest::RunTest(const FString& Parameters)
{
    // The settings stage 2 of the label plan removed from the segmentation sensor (RS ADR-0052): bUseDualPassInstance,
    // InstanceMaterial and bAutoLabelOnInit. A call that passes one names no property, so the strict pass refuses the
    // whole call with no special text (-32004 config_path_invalid), at attach (nothing attached) and at configure
    // (nothing applied).
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }
    auto Find = [Host](const TCHAR* Name) -> UActorComponent*
    {
        for (UActorComponent* C : Host->GetComponents()) { if (C && C->GetName() == Name) { return C; } }
        return nullptr;
    };
    auto Attach = [&](const TCHAR* Name, const TSharedRef<FJsonObject>& Config)
    {
        TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        P->SetStringField(TEXT("type_name"), TEXT("SemanticSegmentationSensor"));
        P->SetStringField(TEXT("name"), Name);
        P->SetStringField(TEXT("control_mode"), TEXT("Manual"));
        P->SetBoolField(TEXT("ensure_controller"), false);
        P->SetObjectField(TEXT("config"), Config);
        return CallRpc(Api, TEXT("attach_sensor"), P);
    };
    // Each removed key with a value its property would have taken (a material's path for InstanceMaterial), so the
    // refusal can only come from the property being gone, not from a value of the wrong type.
    const TCHAR* const StencilMaterialPath = TEXT("/RealisticSensors/Materials/MI_SemanticStencil.MI_SemanticStencil");
    auto SetRemoved = [StencilMaterialPath](FJsonObject& Config, const TCHAR* Key, bool bValue)
    {
        if (FCString::Strcmp(Key, TEXT("Config.InstanceMaterial")) == 0) { Config.SetStringField(Key, StencilMaterialPath); }
        else { Config.SetBoolField(Key, bValue); }
    };
    const TCHAR* const Removed[] = {
        TEXT("Config.bUseDualPassInstance"), TEXT("Config.InstanceMaterial"), TEXT("Config.bAutoLabelOnInit") };
    for (const TCHAR* Key : Removed)
    {
        TSharedRef<FJsonObject> Config = MakeShared<FJsonObject>();
        Config->SetBoolField(TEXT("Config.bEnableInstanceOutput"), true);
        SetRemoved(*Config, Key, true);
        TestEqual(FString::Printf(TEXT("attach_sensor with %s: refused"), Key), Outcome(Attach(TEXT("SegRemoved"), Config)),
            FString::Printf(TEXT("-32004 config_path_invalid config.%s"), Key));
        TestNull(TEXT("...and nothing was attached"), Find(TEXT("SegRemoved")));
    }

    const RealisticSensorsTests::FRpcReply Attached = Attach(TEXT("Seg"), MakeShared<FJsonObject>());
    const TSharedPtr<FJsonObject>* Result = nullptr;
    FString SegId;
    if (Attached.Body.IsValid() && Attached.Body->TryGetObjectField(TEXT("result"), Result)) { (*Result)->TryGetStringField(TEXT("sensor_id"), SegId); }
    if (!TestFalse(TEXT("precondition: a segmentation sensor attached without it"), SegId.IsEmpty())) { return false; }
    USemanticSegmentationSensor* Seg = Cast<USemanticSegmentationSensor>(Find(TEXT("Seg")));
    if (!TestNotNull(TEXT("precondition: the attached sensor"), Seg)) { return false; }
    for (const TCHAR* Key : Removed)
    {
        // The removed key beside a valid one: the whole call is refused, the valid key with it.
        const bool bTrackBefore = Seg->Config.bAutoTrackInstances;
        TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("sensor_id"), SegId);
        TSharedRef<FJsonObject> Config = MakeShared<FJsonObject>();
        Config->SetBoolField(TEXT("Config.bAutoTrackInstances"), !bTrackBefore);
        SetRemoved(*Config, Key, false);
        P->SetObjectField(TEXT("config"), Config);
        TestEqual(FString::Printf(TEXT("configure_sensor with %s and a valid key: refused"), Key),
            Outcome(CallRpc(Api, TEXT("configure_sensor"), P)), FString::Printf(TEXT("-32004 config_path_invalid config.%s"), Key));
        TestEqual(TEXT("...and the valid key was not applied"), Seg->Config.bAutoTrackInstances, bTrackBefore);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiConfigPathRpcRefusalsTest,
    "RealisticSensors.Api.ConfigPaths.RpcRefusals",
    ConfigPathTestFlags)
bool FRsApiConfigPathRpcRefusalsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }

    auto Attach = [&](const TCHAR* Type, const TCHAR* Name, const TSharedRef<FJsonObject>& Config)
    {
        TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        P->SetStringField(TEXT("type_name"), Type);
        P->SetStringField(TEXT("name"), Name);
        P->SetStringField(TEXT("control_mode"), TEXT("Manual"));
        P->SetBoolField(TEXT("ensure_controller"), false);
        P->SetObjectField(TEXT("config"), Config);
        return CallRpc(Api, TEXT("attach_sensor"), P);
    };
    auto Configure = [&](const FString& SensorId, const TSharedRef<FJsonObject>& Config)
    {
        TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("sensor_id"), SensorId);
        P->SetObjectField(TEXT("config"), Config);
        return CallRpc(Api, TEXT("configure_sensor"), P);
    };
    auto SensorId = [](const RealisticSensorsTests::FRpcReply& R)
    {
        const TSharedPtr<FJsonObject>* Result = nullptr;
        FString Id;
        if (R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)) { (*Result)->TryGetStringField(TEXT("sensor_id"), Id); }
        return Id;
    };
    auto Find = [Host](const TCHAR* Name) -> UActorComponent*
    {
        for (UActorComponent* C : Host->GetComponents()) { if (C && C->GetName() == Name) { return C; } }
        return nullptr;
    };

    const FString RgbId = SensorId(Attach(TEXT("SceneCaptureSensor"), TEXT("PathRgb"), MakeShared<FJsonObject>()));
    USceneCaptureSensor* Rgb = Cast<USceneCaptureSensor>(Find(TEXT("PathRgb")));
    if (RgbId.IsEmpty() || !TestNotNull(TEXT("precondition: the RGB sensor was attached"), Rgb)) { return false; }
    const FString OutputPathBefore = Rgb->GetCommonSettings().OutputPath;
    const FString SubfolderBefore = Rgb->Outputs.Subfolder;
    const FString MetadataBefore = Rgb->GetCommonSettings().MetadataSubfolder;
    const FString NotSettable = TEXT("-32602 config_key_not_settable ");
    const FString Invalid = TEXT("-32602 param_invalid ");

    // OutputPath: never set by config, whatever its value (the red cases: a UNC path was taken).
    for (const TCHAR* Value : { TEXT("\\\\host\\share\\x"), TEXT("//host/share/x"), TEXT("C:/Windows/Temp/x"), TEXT("Relative") })
    {
        const RealisticSensorsTests::FRpcReply R = Configure(RgbId, OneKey(TEXT("CommonSettings.OutputPath"), Value));
        TestEqual(FString::Printf(TEXT("CommonSettings.OutputPath '%s': refused"), Value), Outcome(R),
                  NotSettable + TEXT("config.CommonSettings.OutputPath"));
        TestTrue(FString::Printf(TEXT("CommonSettings.OutputPath '%s': the message names start_recording and attach_controller (%s)"),
                     Value, *R.ErrorMessage()),
                 R.ErrorMessage().Contains(TEXT("start_recording")) && R.ErrorMessage().Contains(TEXT("attach_controller")));
    }
    TestEqual(TEXT("...and OutputPath is as it was"), Rgb->GetCommonSettings().OutputPath, OutputPathBefore);

    // A Subfolder / MetadataSubfolder: plain folder names below the sensor's own folder, or empty (no output).
    const TCHAR* Escapes[] = {
        TEXT("../../x"), TEXT(".."), TEXT("."), TEXT("a/../b"), TEXT("a\\..\\b"), TEXT("/abs"), TEXT("\\abs"),
        TEXT("C:\\x"), TEXT("C:x"), TEXT("\\\\host\\share"), TEXT("//host/share"), TEXT("\\\\?\\C:\\x"), TEXT("a//b"),
        TEXT("a/"), TEXT("x."), TEXT("a b"), TEXT("CON"), TEXT("a/NUL"),
    };
    for (const TCHAR* Value : Escapes)
    {
        TestEqual(FString::Printf(TEXT("Outputs.Subfolder '%s': refused"), Value),
                  Outcome(Configure(RgbId, OneKey(TEXT("Outputs.Subfolder"), Value))), Invalid + TEXT("config.Outputs.Subfolder"));
        TestEqual(FString::Printf(TEXT("CommonSettings.MetadataSubfolder '%s': refused"), Value),
                  Outcome(Configure(RgbId, OneKey(TEXT("CommonSettings.MetadataSubfolder"), Value))),
                  Invalid + TEXT("config.CommonSettings.MetadataSubfolder"));
    }
    TestEqual(TEXT("...and Subfolder is as it was"), Rgb->Outputs.Subfolder, SubfolderBefore);
    TestEqual(TEXT("...and MetadataSubfolder is as it was"), Rgb->GetCommonSettings().MetadataSubfolder, MetadataBefore);
    for (const TCHAR* Value : { TEXT("rgb2"), TEXT("a/b"), TEXT("a\\b"), TEXT("") })
    {
        TestEqual(FString::Printf(TEXT("Outputs.Subfolder '%s': applied"), Value),
                  Outcome(Configure(RgbId, OneKey(TEXT("Outputs.Subfolder"), Value))), FString(TEXT("<applied>")));
        TestEqual(FString::Printf(TEXT("Outputs.Subfolder '%s': set"), Value), Rgb->Outputs.Subfolder, FString(Value));
    }

    // Inside an array element: the DVS's Outputs, at attach (nothing is attached) and by configure_sensor.
    auto DvsOutputs = [](const TCHAR* Subfolder)
    {
        TSharedRef<FJsonObject> Element = MakeShared<FJsonObject>();
        Element->SetBoolField(TEXT("bEnabled"), true);
        Element->SetStringField(TEXT("Subfolder"), Subfolder);
        Element->SetStringField(TEXT("OutputType"), TEXT("EventsCSV"));
        TSharedRef<FJsonObject> Config = MakeShared<FJsonObject>();
        Config->SetArrayField(TEXT("Outputs"), { MakeShared<FJsonValueObject>(Element) });
        return Config;
    };
    TestEqual(TEXT("attach_sensor with an Outputs element whose Subfolder climbs out: refused"),
              Outcome(Attach(TEXT("DVSSensor"), TEXT("PathDvsRefused"), DvsOutputs(TEXT("../x")))), Invalid + TEXT("config.Outputs"));
    TestNull(TEXT("...and nothing was attached"), Find(TEXT("PathDvsRefused")));
    const FString DvsId = SensorId(Attach(TEXT("DVSSensor"), TEXT("PathDvs"), DvsOutputs(TEXT("events"))));
    UDVSSensor* Dvs = Cast<UDVSSensor>(Find(TEXT("PathDvs")));
    if (DvsId.IsEmpty() || !TestNotNull(TEXT("precondition: the DVS was attached with a plain Subfolder"), Dvs)) { return false; }
    TestEqual(TEXT("configure_sensor with an Outputs element whose Subfolder is absolute: refused"),
              Outcome(Configure(DvsId, DvsOutputs(TEXT("C:/x")))), Invalid + TEXT("config.Outputs"));
    TestTrue(TEXT("...and Outputs is as it was"), Dvs->Outputs.Num() == 1 && Dvs->Outputs[0].Subfolder == TEXT("events"));

    // An FFilePath (or one of its members): refused, whatever the value.
    TestEqual(TEXT("the DVS's Config.CustomTraversalFilePath.FilePath: refused"),
              Outcome(Configure(DvsId, OneKey(TEXT("Config.CustomTraversalFilePath.FilePath"), TEXT("C:/Windows/win.ini")))),
              NotSettable + TEXT("config.Config.CustomTraversalFilePath.FilePath"));
    TestTrue(TEXT("...and it is as it was"), Dvs->Config.CustomTraversalFilePath.FilePath.IsEmpty());

    // At attach: OutputPath refused, and nothing attached.
    TestEqual(TEXT("attach_sensor with CommonSettings.OutputPath: refused"),
              Outcome(Attach(TEXT("SceneCaptureSensor"), TEXT("PathRgbRefused"), OneKey(TEXT("CommonSettings.OutputPath"), TEXT("x")))),
              NotSettable + TEXT("config.CommonSettings.OutputPath"));
    TestNull(TEXT("...and nothing was attached"), Find(TEXT("PathRgbRefused")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiConfigPathEveryPathPropertyHandledTest,
    "RealisticSensors.Api.ConfigPaths.EveryPathPropertyHandled",
    ConfigPathTestFlags)
bool FRsApiConfigPathEveryPathPropertyHandledTest::RunTest(const FString& Parameters)
{
    // Properties whose name says Path / Folder / Dir / File and that do NOT name a place on disk, as
    // "<owner struct or class>.<property>". Each needs its reason; a new entry is a decision, not a fix-up.
    const TMap<FString, const TCHAR*> AllowList = {
    };

    // A class attach_sensor can make (FindFirstObject<UClass> by name, a USceneComponent) and configure_sensor can
    // reach, that is a sensor or RS's own.
    TArray<const UClass*> Classes;
    for (TObjectIterator<UClass> It; It; ++It)
    {
        const UClass* Class = *It;
        if (!Class->HasAnyClassFlags(CLASS_Native) || Class->HasAnyClassFlags(CLASS_Deprecated | CLASS_NewerVersionExists)
            || !Class->IsChildOf(USceneComponent::StaticClass()))
        {
            continue;
        }
        if (Class->ImplementsInterface(USensorInterface::StaticClass())
            || Class->GetOutermost()->GetName().StartsWith(TEXT("/Script/RealisticSensors")))
        {
            Classes.Add(Class);
        }
    }

    auto IsPathName = [](const FString& Name)
    {
        for (const TCHAR* Word : { TEXT("Path"), TEXT("Folder"), TEXT("Dir"), TEXT("File") })
        {
            if (Name.Contains(Word, ESearchCase::IgnoreCase)) { return true; }
        }
        return false;
    };
    auto IsStringLike = [](const FProperty* P)
    {
        if (const FArrayProperty* A = CastField<FArrayProperty>(P)) { P = A->Inner; }
        if (CastField<FStrProperty>(P) || CastField<FNameProperty>(P)) { return true; }
        const FStructProperty* S = CastField<FStructProperty>(P);
        return S && (S->Struct->GetPathName() == TEXT("/Script/CoreUObject.FilePath")
                     || S->Struct->GetPathName() == TEXT("/Script/CoreUObject.DirectoryPath"));
    };

    TSet<FString> Seen;        // "<owner>.<property>" of every property visited, path-named or not
    TSet<FString> Unhandled;   // the failures, each once
    TSet<FString> Handled;
    TSet<FString> AllowedSeen;
    TFunction<void(const UStruct*, TSet<const UStruct*>&)> Walk = [&](const UStruct* Struct, TSet<const UStruct*>& Path)
    {
        if (Path.Contains(Struct)) { return; }   // a struct that holds an array of itself
        Path.Add(Struct);
        for (TFieldIterator<FProperty> It(Struct, EFieldIteratorFlags::IncludeSuper); It; ++It)
        {
            const FProperty* Prop = *It;
            const UStruct* Owner = Prop->GetOwnerStruct();
            const FString Id = (Owner ? Owner->GetName() : FString(TEXT("?"))) + TEXT(".") + Prop->GetName();
            Seen.Add(Id);
            if (IsStringLike(Prop) && IsPathName(Prop->GetName()))
            {
                if (USensorApiSubsystem::RpcPathRule(Prop) != ERsRpcPathRule::None) { Handled.Add(Id); }
                else if (AllowList.Contains(Id)) { AllowedSeen.Add(Id); }
                else { Unhandled.Add(Id); }
            }
            const FProperty* Value = Prop;
            if (const FArrayProperty* Array = CastField<FArrayProperty>(Prop)) { Value = Array->Inner; }
            if (const FStructProperty* Nested = CastField<FStructProperty>(Value))
            {
                Walk(Nested->Struct, Path);
            }
        }
        Path.Remove(Struct);
    };
    for (const UClass* Class : Classes)
    {
        TSet<const UStruct*> Path;
        Walk(Class, Path);
    }

    // The walk is a measurement only if it reaches what it must: every sensor class, nested structs, array elements.
    TestTrue(FString::Printf(TEXT("the walk covers the sensor classes (%d classes)"), Classes.Num()),
             Classes.Contains(UDVSSensor::StaticClass()) && Classes.Contains(USceneCaptureSensor::StaticClass()));
    for (const TCHAR* Must : { TEXT("SensorCommonSettings.OutputPath"), TEXT("SensorCommonSettings.MetadataSubfolder"),
                               TEXT("ImageOutputConfig.Subfolder"), TEXT("DVSOutputConfig.Subfolder"),
                               TEXT("DVSConfig.CustomTraversalFilePath"), TEXT("FilePath.FilePath") })
    {
        TestTrue(FString::Printf(TEXT("the walk reached %s, and the rule handles it"), Must), Handled.Contains(Must));
    }
    TArray<FString> Failures = Unhandled.Array();
    Failures.Sort();
    for (const FString& Id : Failures)
    {
        AddError(FString::Printf(TEXT("%s names a path and is neither handled by USensorApiSubsystem::RpcPathRule nor on "
                                      "this test's allow-list: decide which, and say why"), *Id));
    }
    for (const TPair<FString, const TCHAR*>& Entry : AllowList)
    {
        TestTrue(FString::Printf(TEXT("allow-list entry %s still exists (a stale entry would hide a later property of that name)"),
                     *Entry.Key), Seen.Contains(Entry.Key));
    }
    AddInfo(FString::Printf(TEXT("%d classes; path properties handled: %s; allowed: %s"), Classes.Num(),
        *FString::Join(Handled.Array(), TEXT(", ")), *FString::Join(AllowedSeen.Array(), TEXT(", "))));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
