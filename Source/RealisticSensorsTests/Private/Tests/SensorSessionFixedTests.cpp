// SensorSessionFixedTests.cpp — a sensor's raster is fixed for a session (testbed 2.1c C1/C3).
//
// A camera sensor's ImageWidth / ImageHeight and the cube's FaceResolution size what the sensor
// builds at InitializeSensor: its render targets, its readback queues, its buffers. configure_sensor
// only wrote the field, and SetResolution rebuilt the base target alone, so a resized segmentation
// sensor kept its old-size InstanceRT and instance queue (thermal's two targets too) and nothing
// rebuilt a target between sessions. Now one path takes every change
// (FSensorInterfaceUtils::ChangeSessionFixedField):
//
//   ConfigureRefusedMidSession          while a running session records the sensor, configure_sensor
//                                       naming a session-fixed field is refused with -32011, naming
//                                       the field and the controller, and NO other key of the call
//                                       is applied; a Config.* key alone still applies mid-session.
//   SetResolutionRefusedMidSession      SetResolution returns false mid-session, the raster unchanged.
//   BetweenSessionsRebuildsAtNextSession
//                                       between two world sessions a driven segmentation sensor is
//                                       shut down, NOT initialized again: the closed session's
//                                       sensor_config.json keeps its bytes (its resolution, its final
//                                       session_stats). The next session initializes it, and the base
//                                       target, InstanceRT, both readback queues and that session's
//                                       sensor_config.json `resolution` are the new size. It stays in
//                                       the world recorder's list.
//   UnregisteredDrivenSensorNotReinitialized
//                                       a World sensor its recorder no longer lists is shut down too,
//                                       never initialized in place: its closed session's
//                                       sensor_config.json and instance_map.json keep their bytes.
//   ManualReinitializedInPlace          a Manual sensor (nothing would initialize it) is initialized
//                                       again in place at the new size.
//   OutOfRangeRefused                   a value outside the field's range (ImageWidth/ImageHeight
//                                       1..8192, FaceResolution 64..2048), or not a JSON number, is
//                                       refused with -32602 before anything is written, by
//                                       configure_sensor, attach_sensor and SetResolution: a 0-size
//                                       render target is a fatal engine check at init (for a Manual
//                                       sensor, inside the call).
//   CubeFaceResolution                  the cube's FaceResolution follows the same rules.
//   RefusalCarriesErrorData             on the wire (the /rpc route, not the dispatch alone) the
//                                       -32011 refusal carries error.data {reason: "session_fixed",
//                                       field, fields}: field and fields are the refused keys' paths
//                                       in params (testbed 2.1d A1).
//   RefusedConfigureLeavesTheSensor     every way configure_sensor refuses (a path that does not apply,
//                                       beside paths that would — strict, testbed 2.1d T3c — a routing
//                                       key, a session-fixed key mid-session, a value out of range) —
//                                       mid-session and between sessions, beside a session-fixed key
//                                       that would shut the sensor down — leaves the sensor as it
//                                       was: its values, still initialized with the same render target, still
//                                       in its controller's running session (2.1c follow-up, testbed
//                                       2.1d T3a). A call whose every path applies still applies.
//   EditorRefusalReverts                an editor edit (PreEditChange, the write, PostEditChangeProperty,
//                                       as the Details panel and set_editor_property make it) that the
//                                       one path refuses is put back: ImageWidth mid-session, ImageWidth
//                                       out of range between sessions, the cube's FaceResolution out of
//                                       range. The refused value stayed in the field (2.1c follow-up,
//                                       testbed 2.1d T5). An edit it accepts holds.
//
//   RecommendedDefaultsTakeTheOnePath   SetRecommendedDefaults is refused WHOLE while a running
//                                       session records the sensor: one Error, and nothing changes
//                                       (raster, render target, Outputs, CaptureSource, ShowFlags,
//                                       bUsingLumen, a DVS's ProcessingMode / ReadbackMode). Between
//                                       sessions it applies, the raster through SetResolution: a
//                                       Manual sensor is initialized again in place at 640x480 with
//                                       its default outputs. It wrote the raster directly (the
//                                       render target kept the old size), and mid-session refused
//                                       only the raster while the rest still applied (testbed 2.1i).
//
// The thermal half (a re-initialized thermal sensor keeps every level's state) is
// RealisticSensors.Thermal.ResizeBetweenSessionsKeepsLevels, in ThermalResizeLevelsTests.cpp.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.SessionFixed;Quit"

#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/DVS/DVSSensor.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorAsyncReadback.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** Relative to ProjectSavedDir (StartRecording's OutputPath, a controller's OutputPath). */
    const TCHAR* OutputRoot = TEXT("RealisticSensorsTests/SessionFixed");

    FString OutputDir(const TCHAR* Leaf)
    {
        return FSensorInterfaceUtils::ResolveOutputPath(FString(OutputRoot) / Leaf);
    }

    void DeleteOutputDir(const TCHAR* Leaf)
    {
        IFileManager::Get().DeleteDirectory(*OutputDir(Leaf), /*RequireExists*/ false, /*Tree*/ true);
    }

    FString ReadText(const FString& Path)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        FString Text;
        FFileHelper::LoadFileToString(Text, *Path);
        return Text;
    }

    TSharedPtr<FJsonObject> ParseJson(const FString& Text)
    {
        TSharedPtr<FJsonObject> Root;
        return FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) ? Root : nullptr;
    }

    /** sensor_config.json's "resolution" as "WxH", or "<none>". */
    FString ConfigResolution(const FString& ConfigText)
    {
        const TSharedPtr<FJsonObject> Root = ParseJson(ConfigText);
        const TSharedPtr<FJsonObject>* Res = nullptr;
        if (!Root.IsValid() || !Root->TryGetObjectField(TEXT("resolution"), Res))
        {
            return TEXT("<none>");
        }
        return FString::Printf(TEXT("%dx%d"), (int32)(*Res)->GetNumberField(TEXT("width")), (int32)(*Res)->GetNumberField(TEXT("height")));
    }

    FString SizeOf(const UTextureRenderTarget2D* RT)
    {
        return RT ? FString::Printf(TEXT("%dx%d"), RT->SizeX, RT->SizeY) : FString(TEXT("<none>"));
    }

    FString SizeOf(const FSensorAsyncReadback* Queue)
    {
        return Queue ? FString::Printf(TEXT("%dx%d"), Queue->GetImageSize().X, Queue->GetImageSize().Y) : FString(TEXT("<none>"));
    }

    FString SensorId(const UActorComponent* Comp)
    {
        return FString::Printf(TEXT("%s::%s"), *Comp->GetOwner()->GetName(), *Comp->GetName());
    }

    /** configure_sensor through the real handler. Code 0 on success. */
    TSharedPtr<FJsonObject> Configure(USensorApiSubsystem* Api, const FString& Id, const TCHAR* ConfigJson, int32& OutCode, FString& OutMsg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("sensor_id"), Id);
        P->SetObjectField(TEXT("config"), ParseJson(ConfigJson));
        OutCode = 0;
        OutMsg.Reset();
        return Api->InvokeMethod(TEXT("configure_sensor"), P, OutCode, OutMsg);
    }

    USemanticSegmentationSensor* AddSeg(AActor* Host, const TCHAR* Name, ESensorControlMode Mode, int32 W, int32 H)
    {
        USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Host, FName(Name));
        Seg->GetCommonSettings().ControlMode = Mode;
        Seg->GetCommonSettings().bExportFrameMetadata = false;
        Seg->Config.bEnableInstanceOutput = true;
        Seg->ImageWidth = W;
        Seg->ImageHeight = H;
        Host->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);   // what its BeginPlay does
        return Seg;
    }

    bool ListsSensor(const FSensorCaptureDriver& Driver, const UObject* Sensor)
    {
        return Driver.GetSensors().ContainsByPredicate([Sensor](const TScriptInterface<ISensorInterface>& S) { return S.GetObject() == Sensor; });
    }
}

// ----------------------------------------------------------------------------
// Mid-session: configure_sensor is refused whole
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedConfigureRefusedTest,
    "RealisticSensors.SessionFixed.ConfigureRefusedMidSession", TestFlags)

bool FRSSessionFixedConfigureRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    DeleteOutputDir(TEXT("Refused"));
    AddExpectedErrorPlain(TEXT("'ImageWidth' is fixed for a session"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("'ImageHeight' is fixed for a session"), EAutomationExpectedErrorFlags::Contains, 1);

    USemanticSegmentationSensor* Seg = AddSeg(Fx.HostActor, TEXT("SegRefused"), ESensorControlMode::Group, 64, 48);
    Fx.Controller->OutputPath = OutputDir(TEXT("Refused"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    Fx.Controller->StartCapturing();
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        Fx.Controller->StopCapturing();
        return false;
    }
    UTextureRenderTarget2D* InstanceRTBefore = Seg->InstanceRT;
    const float FovBefore = Seg->FOVAngle;
    const bool bMetaBefore = Seg->GetCommonSettings().bExportFrameMetadata;

    // One session-fixed key, beside two keys that would apply on their own: nothing applies.
    int32 Code = 0;
    FString Msg;
    const TSharedPtr<FJsonObject> Reply = Configure(Api, SensorId(Seg),
        TEXT(R"({"FOVAngle": 30.0, "ImageWidth": 32, "CommonSettings.bExportFrameMetadata": true})"), Code, Msg);
    TestFalse(TEXT("refused: no result"), Reply.IsValid());
    TestEqual(TEXT("refused with RsErr_SessionFixed"), Code, -32011);
    TestTrue(FString::Printf(TEXT("the message names the field and the controller: '%s'"), *Msg),
        Msg.Contains(TEXT("'ImageWidth'")) && Msg.Contains(FString::Printf(TEXT("controller '%s'"), *Fx.Controller->GetName())));
    TestEqual(TEXT("the raster is unchanged"), FString::Printf(TEXT("%dx%d"), Seg->ImageWidth, Seg->ImageHeight), FString(TEXT("64x48")));
    TestEqual(TEXT("the other keys of the call were NOT applied: FOVAngle"), Seg->FOVAngle, FovBefore);
    TestEqual(TEXT("...nor CommonSettings.bExportFrameMetadata"), Seg->GetCommonSettings().bExportFrameMetadata, bMetaBefore);
    TestTrue(TEXT("the sensor is still initialized, with the same InstanceRT"), Seg->IsInitialized() && Seg->InstanceRT == InstanceRTBefore);
    TestEqual(TEXT("...at the old size"), SizeOf(Seg->InstanceRT.Get()), FString(TEXT("64x48")));

    // ImageHeight alone, written as a key in any order, is refused too.
    Configure(Api, SensorId(Seg), TEXT(R"({"ImageHeight": 24})"), Code, Msg);
    TestEqual(TEXT("ImageHeight is refused too"), Code, -32011);
    TestEqual(TEXT("...and is unchanged"), Seg->ImageHeight, 48);

    // The callers that configure mid-session (golden_output.py, stages S12-S14, D00, D01) send
    // Config.* and other keys only: they still apply.
    const TSharedPtr<FJsonObject> Ok = Configure(Api, SensorId(Seg), TEXT(R"({"FOVAngle": 30.0})"), Code, Msg);
    TestTrue(FString::Printf(TEXT("a call without a session-fixed key applies mid-session (%d %s)"), Code, *Msg), Ok.IsValid());
    TestEqual(TEXT("...FOVAngle applied"), Seg->FOVAngle, 30.0f);

    Fx.Controller->StopCapturing();
    DeleteOutputDir(TEXT("Refused"));
    return true;
}

// ----------------------------------------------------------------------------
// Mid-session: the refusal's error.data, as a client reads it off the wire
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedRefusalCarriesErrorDataTest,
    "RealisticSensors.SessionFixed.RefusalCarriesErrorData", TestFlags)

bool FRSSessionFixedRefusalCarriesErrorDataTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    DeleteOutputDir(TEXT("ErrorData"));
    AddExpectedErrorPlain(TEXT("is fixed for a session"), EAutomationExpectedErrorFlags::Contains, 1);

    USemanticSegmentationSensor* Seg = AddSeg(Fx.HostActor, TEXT("SegErrorData"), ESensorControlMode::Group, 64, 48);
    Fx.Controller->OutputPath = OutputDir(TEXT("ErrorData"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    Fx.Controller->StartCapturing();
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        Fx.Controller->StopCapturing();
        return false;
    }

    // Two session-fixed keys beside one that would apply on its own: the call is refused whole,
    // and the data names the session-fixed keys, not FOVAngle.
    const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc":"2.0","id":1,"method":"configure_sensor","params":{"sensor_id":"%s","config":{"FOVAngle":30.0,"ImageWidth":32,"ImageHeight":24}}})"),
        *SensorId(Seg)));
    TestEqual(TEXT("refused with RsErr_SessionFixed"), R.ErrorCode(), -32011);
    TestTrue(TEXT("the error carries a data object"), R.ErrorData().IsValid());
    TestEqual(TEXT("data.reason"), R.ErrorDataString(TEXT("reason")), FString(TEXT("session_fixed")));
    TestEqual(TEXT("data.field: the first refused key's path in params"), R.ErrorDataString(TEXT("field")), FString(TEXT("config.ImageWidth")));
    TArray<FString> Fields;
    if (const TSharedPtr<FJsonObject> Data = R.ErrorData())
    {
        Data->TryGetStringArrayField(TEXT("fields"), Fields);
    }
    TestEqual(TEXT("data.fields: every refused key, in call order"), FString::Join(Fields, TEXT(",")),
        FString(TEXT("config.ImageWidth,config.ImageHeight")));
    TestEqual(TEXT("the raster is unchanged"), FString::Printf(TEXT("%dx%d"), Seg->ImageWidth, Seg->ImageHeight), FString(TEXT("64x48")));

    Fx.Controller->StopCapturing();
    DeleteOutputDir(TEXT("ErrorData"));
    return true;
}

// ----------------------------------------------------------------------------
// A refused configure_sensor leaves the sensor as it was
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedRefusedConfigureLeavesSensorTest,
    "RealisticSensors.SessionFixed.RefusedConfigureLeavesTheSensor", TestFlags)

bool FRSSessionFixedRefusedConfigureLeavesSensorTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();   // one call below goes over the wire, for its error.data
    DeleteOutputDir(TEXT("RefusedLeaves"));
    AddExpectedErrorPlain(TEXT("must be in [1, 8192]"), EAutomationExpectedErrorFlags::Contains, 2);
    AddExpectedErrorPlain(TEXT("'ImageWidth' is fixed for a session"), EAutomationExpectedErrorFlags::Contains, 1);

    USemanticSegmentationSensor* Seg = AddSeg(Fx.HostActor, TEXT("SegRefusedLeaves"), ESensorControlMode::Group, 64, 48);
    Fx.Controller->OutputPath = OutputDir(TEXT("RefusedLeaves"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    Fx.Controller->StartCapturing();
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        Fx.Controller->StopCapturing();
        return false;
    }
    UTextureRenderTarget2D* TargetBefore = Seg->GetRenderTarget();
    const float FovBefore = Seg->FOVAngle;
    auto ExpectAsItWas = [&](const FString& What, bool bInSession)
    {
        TestEqual(What + TEXT(": the raster is unchanged"), FString::Printf(TEXT("%dx%d"), Seg->ImageWidth, Seg->ImageHeight), FString(TEXT("64x48")));
        TestEqual(What + TEXT(": FOVAngle is unchanged"), Seg->FOVAngle, FovBefore);
        TestEqual(What + TEXT(": the sink list is unchanged"),
            FString::JoinBy(Seg->GetCommonSettings().Sinks, TEXT(","), [](const FName& N) { return N.ToString(); }), FString(TEXT("files")));
        TestTrue(What + TEXT(": the mode is unchanged"), Seg->GetCommonSettings().ControlMode == ESensorControlMode::Group);
        TestTrue(What + TEXT(": still initialized, with the same render target"), Seg->IsInitialized() && Seg->GetRenderTarget() == TargetBefore);
        TestEqual(What + TEXT(": ...at the old size"), SizeOf(Seg->GetRenderTarget()), FString(TEXT("64x48")));
        TestEqual(What + TEXT(": still in its controller's running session (or not, as before)"),
            Fx.Controller->GetCaptureDriver().HoldsInRunningSession(Seg), bInSession);
    };
    struct FCase { const TCHAR* What; const TCHAR* Json; int32 Code; };
    auto Run = [&](const FCase& C, bool bInSession)
    {
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> Reply = Configure(Api, SensorId(Seg), C.Json, Code, Msg);
        TestFalse(FString::Printf(TEXT("%s: refused"), C.What), Reply.IsValid());
        TestEqual(FString::Printf(TEXT("%s: with %d (%s)"), C.What, C.Code, *Msg), Code, C.Code);
        ExpectAsItWas(C.What, bInSession);
    };

    // In a running session.
    const FCase MidSession[] = {
        { TEXT("mid-session, no path applies"),        TEXT(R"({"NoSuchProperty": 1, "Config.NoSuchMember": 2})"), -32004 },
        { TEXT("mid-session, a path that applies beside one that does not"),
                                                       TEXT(R"({"FOVAngle": 30.0, "NoSuchProperty": 1})"), -32004 },
        { TEXT("mid-session, an array on an initialized sensor and a typo"),
                                                       TEXT(R"({"CommonSettings.Sinks": [], "NoSuchProperty": 1})"), -32004 },
        { TEXT("mid-session, a routing key"),          TEXT(R"({"FOVAngle": 30.0, "CommonSettings.ControlMode": "Manual"})"), -32602 },
        { TEXT("mid-session, a session-fixed key"),    TEXT(R"({"FOVAngle": 30.0, "ImageWidth": 32})"), -32011 },
        { TEXT("mid-session, a value out of range"),   TEXT(R"({"FOVAngle": 30.0, "ImageWidth": 0})"), -32602 },
    };
    for (const FCase& C : MidSession) { Run(C, true); }
    {
        // On the wire: the strict refusal's data names the path that did not apply, not the one that would have.
        const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api, FString::Printf(
            TEXT(R"({"jsonrpc":"2.0","id":1,"method":"configure_sensor","params":{"sensor_id":"%s","config":{"FOVAngle":30.0,"NoSuchProperty":1}}})"),
            *SensorId(Seg)));
        TestEqual(TEXT("mid-session, mixed, on the wire: -32004"), R.ErrorCode(), -32004);
        TestEqual(TEXT("...data.reason"), R.ErrorDataString(TEXT("reason")), FString(TEXT("config_path_invalid")));
        TestEqual(TEXT("...data.field"), R.ErrorDataString(TEXT("field")), FString(TEXT("config.NoSuchProperty")));
        TArray<FString> Fields;
        if (const TSharedPtr<FJsonObject> Data = R.ErrorData()) { Data->TryGetStringArrayField(TEXT("fields"), Fields); }
        TestEqual(TEXT("...data.fields: only the path that did not apply"), FString::Join(Fields, TEXT(",")), FString(TEXT("config.NoSuchProperty")));
        ExpectAsItWas(TEXT("mid-session, mixed, on the wire"), true);
    }

    // Between sessions the sensor stays initialized, and an accepted session-fixed key would shut it down
    // (BetweenSessionsRebuildsAtNextSession). A refused call that carries one must not.
    Fx.Controller->StopCapturing();
    if (!TestTrue(TEXT("precondition: between sessions the sensor is still initialized"), Seg->IsInitialized())) { return false; }
    const FCase Between[] = {
        { TEXT("between sessions, a session-fixed key beside a routing key"),
                                                       TEXT(R"({"ImageWidth": 32, "CommonSettings.ControlMode": "World"})"), -32602 },
        { TEXT("between sessions, a session-fixed key out of range"),
                                                       TEXT(R"({"ImageWidth": 0, "FOVAngle": 30.0})"), -32602 },
        { TEXT("between sessions, no path applies"),   TEXT(R"({"NoSuchProperty": 1})"), -32004 },
        // Without the strict check this one applied ImageWidth, which shut the sensor down, and reported
        // NoSuchProperty in `skipped`.
        { TEXT("between sessions, a session-fixed key beside a path that does not apply"),
                                                       TEXT(R"({"ImageWidth": 32, "NoSuchProperty": 1})"), -32004 },
        { TEXT("between sessions, a path that applies beside an array value that does not"),
                                                       TEXT(R"({"FOVAngle": 30.0, "CommonSettings.Sinks": "files"})"), -32004 },
    };
    for (const FCase& C : Between) { Run(C, false); }

    // A call whose every path applies still applies, whole, and its reply has no `skipped`.
    {
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> Reply = Configure(Api, SensorId(Seg),
            TEXT(R"({"FOVAngle": 30.0, "CommonSettings.bExportFrameMetadata": true})"), Code, Msg);
        TestTrue(FString::Printf(TEXT("all good: applied (%d %s)"), Code, *Msg), Reply.IsValid());
        if (Reply.IsValid())
        {
            TestEqual(TEXT("all good: applied_count"), Reply->GetIntegerField(TEXT("applied_count")), 2);
            TestFalse(TEXT("all good: no `skipped` in the reply"), Reply->HasField(TEXT("skipped")));
        }
        TestEqual(TEXT("all good: FOVAngle set"), Seg->FOVAngle, 30.0f);
        TestTrue(TEXT("all good: CommonSettings.bExportFrameMetadata set"), Seg->GetCommonSettings().bExportFrameMetadata);
        TestTrue(TEXT("all good: still initialized, with the same render target"), Seg->IsInitialized() && Seg->GetRenderTarget() == TargetBefore);
    }

    DeleteOutputDir(TEXT("RefusedLeaves"));
    return true;
}

// ----------------------------------------------------------------------------
// Mid-session: SetResolution returns false
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedSetResolutionRefusedTest,
    "RealisticSensors.SessionFixed.SetResolutionRefusedMidSession", TestFlags)

bool FRSSessionFixedSetResolutionRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    DeleteOutputDir(TEXT("SetResolution"));
    AddExpectedErrorPlain(TEXT("'ImageWidth/ImageHeight' is fixed for a session"), EAutomationExpectedErrorFlags::Contains, 1);

    USemanticSegmentationSensor* Seg = AddSeg(Fx.HostActor, TEXT("SegSetRes"), ESensorControlMode::Group, 64, 48);
    Fx.Controller->OutputPath = OutputDir(TEXT("SetResolution"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    Fx.Controller->StartCapturing();
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        Fx.Controller->StopCapturing();
        return false;
    }

    TestFalse(TEXT("SetResolution mid-session returns false"), Seg->SetResolution(32, 24));
    TestEqual(TEXT("...the raster is unchanged"), FString::Printf(TEXT("%dx%d"), Seg->ImageWidth, Seg->ImageHeight), FString(TEXT("64x48")));
    TestTrue(TEXT("...and the sensor is still initialized at it"), Seg->IsInitialized() && SizeOf(Seg->GetRenderTarget()) == TEXT("64x48"));

    // Between the controller's sessions it is accepted; the controller initializes it again.
    Fx.Controller->StopCapturing();
    TestTrue(TEXT("SetResolution between sessions returns true"), Seg->SetResolution(32, 24));
    TestFalse(TEXT("...and a driven sensor is left for its owner's next session to initialize"), Seg->IsInitialized());
    Fx.Controller->StartCapturing();
    TestTrue(TEXT("the next session initialized it"), Seg->IsInitialized());
    TestEqual(TEXT("...at the new size"), SizeOf(Seg->GetRenderTarget()), FString(TEXT("32x24")));
    Fx.Controller->StopCapturing();
    DeleteOutputDir(TEXT("SetResolution"));
    return true;
}

// ----------------------------------------------------------------------------
// Between sessions: shut down, rebuilt by the next session in its own folder
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedBetweenSessionsTest,
    "RealisticSensors.SessionFixed.BetweenSessionsRebuildsAtNextSession", TestFlags)

bool FRSSessionFixedBetweenSessionsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("a subsystem is missing")); return false; }
    DeleteOutputDir(TEXT("Between"));
    const FString Root = FString(OutputRoot) / TEXT("Between");

    USemanticSegmentationSensor* Seg = AddSeg(Fx.HostActor, TEXT("SegBetween"), ESensorControlMode::World, 64, 48);
    WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("SessionA"), Root);
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        WS->StopRecording();
        return false;
    }
    const FString FolderA = Seg->GetExportBasePath();
    WS->StopRecording();
    const FString ConfigA = ReadText(FolderA / TEXT("sensor_config.json"));
    const FString MapA = ReadText(FolderA / TEXT("instance_map.json"));
    TestFalse(TEXT("precondition: session A wrote an instance_map.json"), MapA.IsEmpty());
    TestEqual(TEXT("precondition: session A's sensor_config.json states its 64x48 raster"), ConfigResolution(ConfigA), FString(TEXT("64x48")));
    {
        const TSharedPtr<FJsonObject> Parsed = ParseJson(ConfigA);
        const TSharedPtr<FJsonObject>* Stats = nullptr;
        bool bFinal = false;
        TestTrue(TEXT("precondition: ...and its final session_stats"), Parsed.IsValid()
            && Parsed->TryGetObjectField(TEXT("session_stats"), Stats) && (*Stats)->TryGetBoolField(TEXT("final"), bFinal) && bFinal);
    }

    // Between sessions: the change applies, together with the rest of its call.
    int32 Code = 0;
    FString Msg;
    const TSharedPtr<FJsonObject> Reply = Configure(Api, SensorId(Seg), TEXT(R"({"ImageWidth": 32, "ImageHeight": 24, "FOVAngle": 40.0})"), Code, Msg);
    TestTrue(FString::Printf(TEXT("between sessions the call applies (%d %s)"), Code, *Msg), Reply.IsValid());
    TestEqual(TEXT("...the raster is the new one"), FString::Printf(TEXT("%dx%d"), Seg->ImageWidth, Seg->ImageHeight), FString(TEXT("32x24")));
    TestFalse(TEXT("the driven sensor was shut down, not initialized again"), Seg->IsInitialized());
    TestEqual(TEXT("the closed session's sensor_config.json is byte-unchanged"), ReadText(FolderA / TEXT("sensor_config.json")), ConfigA);
    TestEqual(TEXT("...and its instance_map.json"), ReadText(FolderA / TEXT("instance_map.json")), MapA);
    TestTrue(TEXT("it is still in the world recorder's list"), ListsSensor(WS->GetCaptureDriver(), Seg));

    WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("SessionB"), Root);
    TestTrue(TEXT("session B initialized it"), Seg->IsInitialized());
    const FString FolderB = Seg->GetExportBasePath();
    TestNotEqual(TEXT("precondition: session B writes another folder"), FolderB, FolderA);
    TestEqual(TEXT("the base target is the new size"), SizeOf(Seg->GetRenderTarget()), FString(TEXT("32x24")));
    TestEqual(TEXT("InstanceRT is the new size"), SizeOf(Seg->InstanceRT.Get()), FString(TEXT("32x24")));
    TestEqual(TEXT("the base readback queue is the new size"), SizeOf(Seg->AsyncReadback.Get()), FString(TEXT("32x24")));
    TestEqual(TEXT("the instance readback queue is the new size"), SizeOf(Seg->InstanceAsyncReadback.Get()), FString(TEXT("32x24")));
    TestEqual(TEXT("session B's sensor_config.json states the new raster"),
        ConfigResolution(ReadText(FolderB / TEXT("sensor_config.json"))), FString(TEXT("32x24")));
    WS->StopRecording();
    TestEqual(TEXT("session A's sensor_config.json is still byte-unchanged after session B"), ReadText(FolderA / TEXT("sensor_config.json")), ConfigA);
    TestEqual(TEXT("...and its instance_map.json"), ReadText(FolderA / TEXT("instance_map.json")), MapA);

    DeleteOutputDir(TEXT("Between"));
    return true;
}

// ----------------------------------------------------------------------------
// Manual: initialized again in place
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedManualInPlaceTest,
    "RealisticSensors.SessionFixed.ManualReinitializedInPlace", TestFlags)

bool FRSSessionFixedManualInPlaceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    DeleteOutputDir(TEXT("Manual"));

    USemanticSegmentationSensor* Seg = AddSeg(Fx.HostActor, TEXT("SegManual"), ESensorControlMode::Manual, 64, 48);
    Seg->GetCommonSettings().OutputPath = OutputDir(TEXT("Manual"));
    static_cast<ISensorInterface*>(Seg)->InitializeSensor();
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        return false;
    }
    const FString Config = Seg->GetExportBasePath() / TEXT("sensor_config.json");

    TestTrue(TEXT("SetResolution on a Manual sensor returns true"), Seg->SetResolution(32, 24));
    TestTrue(TEXT("...and it is initialized again, in place"), Seg->IsInitialized());
    TestEqual(TEXT("...InstanceRT at the new size"), SizeOf(Seg->InstanceRT.Get()), FString(TEXT("32x24")));
    TestEqual(TEXT("...the instance readback queue at the new size"), SizeOf(Seg->InstanceAsyncReadback.Get()), FString(TEXT("32x24")));
    TestEqual(TEXT("...its sensor_config.json states the new raster"), ConfigResolution(ReadText(Config)), FString(TEXT("32x24")));

    int32 Code = 0;
    FString Msg;
    const TSharedPtr<FJsonObject> Reply = Configure(Api, SensorId(Seg), TEXT(R"({"ImageWidth": 16})"), Code, Msg);
    TestTrue(FString::Printf(TEXT("configure_sensor on a Manual sensor applies (%d %s)"), Code, *Msg), Reply.IsValid());
    TestTrue(TEXT("...and it is initialized again, in place"), Seg->IsInitialized());
    TestEqual(TEXT("...the base target at the new size"), SizeOf(Seg->GetRenderTarget()), FString(TEXT("16x24")));
    TestEqual(TEXT("...InstanceRT at the new size"), SizeOf(Seg->InstanceRT.Get()), FString(TEXT("16x24")));

    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    DeleteOutputDir(TEXT("Manual"));
    return true;
}

// ----------------------------------------------------------------------------
// A driven sensor its owner no longer lists: shut down, never initialized in place
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedUnregisteredTest,
    "RealisticSensors.SessionFixed.UnregisteredDrivenSensorNotReinitialized", TestFlags)

bool FRSSessionFixedUnregisteredTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("a subsystem is missing")); return false; }
    DeleteOutputDir(TEXT("Unregistered"));

    USemanticSegmentationSensor* Seg = AddSeg(Fx.HostActor, TEXT("SegUnregistered"), ESensorControlMode::World, 64, 48);
    WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("SessionA"), FString(OutputRoot) / TEXT("Unregistered"));
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        WS->StopRecording();
        return false;
    }
    const FString FolderA = Seg->GetExportBasePath();
    WS->StopRecording();
    const FString ConfigA = ReadText(FolderA / TEXT("sensor_config.json"));
    const FString MapA = ReadText(FolderA / TEXT("instance_map.json"));
    TestFalse(TEXT("precondition: session A wrote a sensor_config.json and an instance_map.json"), ConfigA.IsEmpty() || MapA.IsEmpty());

    // Its recorder no longer lists it; it is still a World sensor, initialized, its OutputPath session A's.
    WS->UnregisterSensor(TScriptInterface<ISensorInterface>(Seg));
    TestFalse(TEXT("precondition: the world recorder no longer lists it"), ListsSensor(WS->GetCaptureDriver(), Seg));
    TestTrue(TEXT("precondition: it is still initialized"), Seg->IsInitialized());

    int32 Code = 0;
    FString Msg;
    const TSharedPtr<FJsonObject> Reply = Configure(Api, SensorId(Seg), TEXT(R"({"ImageWidth": 32})"), Code, Msg);
    TestTrue(FString::Printf(TEXT("the call applies (%d %s)"), Code, *Msg), Reply.IsValid());
    TestEqual(TEXT("...ImageWidth is 32"), Seg->ImageWidth, 32);
    TestFalse(TEXT("a sensor that is not Manual is shut down, not initialized again in place"), Seg->IsInitialized());
    TestEqual(TEXT("the closed session's sensor_config.json is byte-unchanged"), ReadText(FolderA / TEXT("sensor_config.json")), ConfigA);
    TestEqual(TEXT("...and its instance_map.json"), ReadText(FolderA / TEXT("instance_map.json")), MapA);

    DeleteOutputDir(TEXT("Unregistered"));
    return true;
}

// ----------------------------------------------------------------------------
// A value outside the field's range: refused before anything is written
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedOutOfRangeTest,
    "RealisticSensors.SessionFixed.OutOfRangeRefused", TestFlags)

bool FRSSessionFixedOutOfRangeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    DeleteOutputDir(TEXT("OutOfRange"));
    // 5 configure_sensor calls, 2 SetResolution calls, 1 attach_sensor (the non-number refusal is not logged).
    AddExpectedErrorPlain(TEXT("must be in [1, 8192]"), EAutomationExpectedErrorFlags::Contains, 8);
    AddExpectedErrorPlain(TEXT("'FaceResolution' must be in [64, 2048]"), EAutomationExpectedErrorFlags::Contains, 3);

    // A Manual sensor: an accepted change would initialize it again inside the call.
    USemanticSegmentationSensor* Seg = AddSeg(Fx.HostActor, TEXT("SegRange"), ESensorControlMode::Manual, 64, 48);
    Seg->GetCommonSettings().OutputPath = OutputDir(TEXT("OutOfRange"));
    static_cast<ISensorInterface*>(Seg)->InitializeSensor();
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        return false;
    }
    UTextureRenderTarget2D* InstanceRTBefore = Seg->InstanceRT;
    const float FovBefore = Seg->FOVAngle;
    auto ExpectUnchanged = [&](const FString& What)
    {
        TestEqual(What + TEXT(": the raster is unchanged"), FString::Printf(TEXT("%dx%d"), Seg->ImageWidth, Seg->ImageHeight), FString(TEXT("64x48")));
        TestEqual(What + TEXT(": the other key was not applied"), Seg->FOVAngle, FovBefore);
        TestTrue(What + TEXT(": still initialized, the same InstanceRT"), Seg->IsInitialized() && Seg->InstanceRT == InstanceRTBefore);
    };

    const TCHAR* Bad[] = {
        TEXT(R"({"FOVAngle": 30.0, "ImageWidth": 0})"),
        TEXT(R"({"FOVAngle": 30.0, "ImageWidth": -1})"),
        TEXT(R"({"FOVAngle": 30.0, "ImageWidth": 8193})"),
        TEXT(R"({"FOVAngle": 30.0, "ImageHeight": 0})"),
        TEXT(R"({"FOVAngle": 30.0, "ImageWidth": 32, "ImageHeight": 9000})"),
        TEXT(R"({"FOVAngle": 30.0, "ImageWidth": "32"})"),   // not a number: cannot be range-checked
    };
    for (const TCHAR* Json : Bad)
    {
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> Reply = Configure(Api, SensorId(Seg), Json, Code, Msg);
        TestFalse(FString::Printf(TEXT("%s: refused"), Json), Reply.IsValid());
        TestEqual(FString::Printf(TEXT("%s: with -32602 (%s)"), Json, *Msg), Code, -32602);
        TestTrue(FString::Printf(TEXT("%s: the message names the range: '%s'"), Json, *Msg), Msg.Contains(TEXT("[1, 8192]")));
        ExpectUnchanged(Json);
    }

    // The C++ path: SetResolution refuses the same values.
    TestFalse(TEXT("SetResolution(0, 48) is refused"), Seg->SetResolution(0, 48));
    ExpectUnchanged(TEXT("SetResolution(0, 48)"));
    TestFalse(TEXT("SetResolution(64, 8193) is refused"), Seg->SetResolution(64, 8193));
    ExpectUnchanged(TEXT("SetResolution(64, 8193)"));
    TestTrue(TEXT("the bounds themselves are accepted"), Seg->SetResolution(1, 8192) && Seg->SetResolution(64, 48));

    // attach_sensor's config takes the same path: refused, and no component is left behind.
    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();
    if (!TestNotNull(TEXT("the attach host spawned"), Host)) { return false; }
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        P->SetStringField(TEXT("type_name"), TEXT("SceneCaptureSensor"));
        P->SetStringField(TEXT("name"), TEXT("AttachRange"));
        P->SetStringField(TEXT("control_mode"), TEXT("Manual"));
        P->SetBoolField(TEXT("ensure_controller"), false);
        P->SetObjectField(TEXT("config"), ParseJson(TEXT(R"({"ImageWidth": 0})")));
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> Reply = Api->InvokeMethod(TEXT("attach_sensor"), P, Code, Msg);
        TestFalse(TEXT("attach_sensor with ImageWidth 0: refused"), Reply.IsValid());
        TestEqual(FString::Printf(TEXT("...with -32602 (%s)"), *Msg), Code, -32602);
        int32 Left = 0;
        for (UActorComponent* C : Host->GetComponentsByInterface(USensorInterface::StaticClass()))
        {
            Left += (C && IsValid(C) && C->GetName() == TEXT("AttachRange")) ? 1 : 0;
        }
        TestEqual(TEXT("...and no sensor is left on the host"), Left, 0);
    }

    // The cube: 64..2048.
    USceneCaptureCubeSensor* Cube = NewObject<USceneCaptureCubeSensor>(Fx.HostActor, FName(TEXT("CubeRange")));
    Cube->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Cube->FaceResolution = 64;
    Fx.HostActor->AddInstanceComponent(Cube);
    Cube->RegisterComponent();
    for (const TCHAR* Json : { TEXT(R"({"FaceResolution": 0})"), TEXT(R"({"FaceResolution": 63})"), TEXT(R"({"FaceResolution": 2049})") })
    {
        int32 Code = 0;
        FString Msg;
        TestFalse(FString::Printf(TEXT("cube %s: refused"), Json), Configure(Api, SensorId(Cube), Json, Code, Msg).IsValid());
        TestEqual(FString::Printf(TEXT("cube %s: with -32602 (%s)"), Json, *Msg), Code, -32602);
        TestEqual(FString::Printf(TEXT("cube %s: FaceResolution unchanged"), Json), Cube->FaceResolution, 64);
    }

    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    DeleteOutputDir(TEXT("OutOfRange"));
    return true;
}

// ----------------------------------------------------------------------------
// The cube's FaceResolution: the same rules
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedCubeTest,
    "RealisticSensors.SessionFixed.CubeFaceResolution", TestFlags)

bool FRSSessionFixedCubeTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("a subsystem is missing")); return false; }
    DeleteOutputDir(TEXT("Cube"));
    const FString Root = FString(OutputRoot) / TEXT("Cube");
    AddExpectedErrorPlain(TEXT("'FaceResolution' is fixed for a session"), EAutomationExpectedErrorFlags::Contains, 1);

    USceneCaptureCubeSensor* Cube = NewObject<USceneCaptureCubeSensor>(Fx.HostActor, FName(TEXT("CubeFixed")));
    Cube->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Cube->GetCommonSettings().bExportFrameMetadata = false;
    Cube->FaceResolution = 64;
    Fx.HostActor->AddInstanceComponent(Cube);
    Cube->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Cube);

    WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("CubeA"), Root);
    if (!Cube->IsInitialized())
    {
        AddError(TEXT("the cube did not initialize under this RHI -- nothing below can run."));
        WS->StopRecording();
        return false;
    }
    const bool bLumenBefore = Cube->bUsingLumen;
    int32 Code = 0;
    FString Msg;
    const FString LumenJson = FString::Printf(TEXT(R"({"bUsingLumen": %s, "FaceResolution": 128})"), bLumenBefore ? TEXT("false") : TEXT("true"));
    const TSharedPtr<FJsonObject> Refused = Configure(Api, SensorId(Cube), *LumenJson, Code, Msg);
    TestFalse(TEXT("mid-session: refused"), Refused.IsValid());
    TestEqual(TEXT("...with RsErr_SessionFixed"), Code, -32011);
    TestTrue(FString::Printf(TEXT("...naming the field and the world session: '%s'"), *Msg),
        Msg.Contains(TEXT("'FaceResolution'")) && Msg.Contains(TEXT("a world recording session")));
    TestEqual(TEXT("...FaceResolution unchanged"), Cube->FaceResolution, 64);
    TestEqual(TEXT("...and the other key not applied"), Cube->bUsingLumen, bLumenBefore);
    TestTrue(TEXT("...the cube still initialized"), Cube->IsInitialized());

    const FString FolderA = Cube->GetExportBasePath();
    WS->StopRecording();
    const FString ConfigA = ReadText(FolderA / TEXT("sensor_config.json"));

    const TSharedPtr<FJsonObject> Applied = Configure(Api, SensorId(Cube), TEXT(R"({"FaceResolution": 128})"), Code, Msg);
    TestTrue(FString::Printf(TEXT("between sessions: applied (%d %s)"), Code, *Msg), Applied.IsValid());
    TestEqual(TEXT("...FaceResolution is 128"), Cube->FaceResolution, 128);
    TestFalse(TEXT("...the driven cube was shut down, not initialized again"), Cube->IsInitialized());
    TestEqual(TEXT("...the closed session's sensor_config.json is byte-unchanged"), ReadText(FolderA / TEXT("sensor_config.json")), ConfigA);

    WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("CubeB"), Root);
    TestTrue(TEXT("session B initialized it"), Cube->IsInitialized());
    const TSharedPtr<FJsonObject> ConfigB = ParseJson(ReadText(Cube->GetExportBasePath() / TEXT("sensor_config.json")));
    double FaceRes = 0.0;
    TestTrue(TEXT("session B's sensor_config.json states face_resolution 128"),
        ConfigB.IsValid() && ConfigB->TryGetNumberField(TEXT("face_resolution"), FaceRes) && FaceRes == 128.0);
    int32 FacesAtNew = 0;
    for (const UTextureRenderTarget2D* FaceRT : Cube->FaceRenderTargets)
    {
        FacesAtNew += SizeOf(FaceRT) == TEXT("128x128") ? 1 : 0;
    }
    TestEqual(TEXT("all six face targets are 128x128"), FacesAtNew, 6);
    WS->StopRecording();

    DeleteOutputDir(TEXT("Cube"));
    return true;
}

// ----------------------------------------------------------------------------
// The editor: a refused edit is put back
// ----------------------------------------------------------------------------

namespace
{
    /** One editor edit as the Details panel and set_editor_property make it: PreEditChange, the write,
     *  PostEditChangeProperty. */
    void EditorEdit(UObject* Obj, FProperty* Prop, TFunctionRef<void()> Write)
    {
        Obj->PreEditChange(Prop);
        Write();
        FPropertyChangedEvent Event(Prop, EPropertyChangeType::ValueSet);
        Obj->PostEditChangeProperty(Event);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedEditorRefusalRevertsTest,
    "RealisticSensors.SessionFixed.EditorRefusalReverts", TestFlags)

bool FRSSessionFixedEditorRefusalRevertsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    DeleteOutputDir(TEXT("EditorRevert"));
    AddExpectedErrorPlain(TEXT("'ImageWidth' is fixed for a session"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("must be in [1, 8192]"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("must be in [64, 2048]"), EAutomationExpectedErrorFlags::Contains, 1);

    FProperty* WidthProp = FindFProperty<FProperty>(UCameraSensorBase::StaticClass(), GET_MEMBER_NAME_CHECKED(UCameraSensorBase, ImageWidth));
    FProperty* FaceProp = FindFProperty<FProperty>(USceneCaptureCubeSensor::StaticClass(), GET_MEMBER_NAME_CHECKED(USceneCaptureCubeSensor, FaceResolution));
    if (!WidthProp || !FaceProp) { AddError(TEXT("a property is missing")); return false; }

    USemanticSegmentationSensor* Seg = AddSeg(Fx.HostActor, TEXT("SegEditor"), ESensorControlMode::Group, 64, 48);
    Fx.Controller->OutputPath = OutputDir(TEXT("EditorRevert"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    Fx.Controller->StartCapturing();
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        Fx.Controller->StopCapturing();
        return false;
    }

    EditorEdit(Seg, WidthProp, [Seg] { Seg->ImageWidth = 32; });
    TestEqual(TEXT("mid-session: the refused width is put back"), Seg->ImageWidth, 64);
    TestTrue(TEXT("...and the sensor is still initialized, still recorded"), Seg->IsInitialized());
    Fx.Controller->StopCapturing();

    EditorEdit(Seg, WidthProp, [Seg] { Seg->ImageWidth = 0; });
    TestEqual(TEXT("between sessions, out of range: the refused width is put back"), Seg->ImageWidth, 64);
    TestTrue(TEXT("...and the sensor was not shut down"), Seg->IsInitialized());

    EditorEdit(Seg, WidthProp, [Seg] { Seg->ImageWidth = 32; });
    TestEqual(TEXT("between sessions, in range: the edit holds"), Seg->ImageWidth, 32);
    TestFalse(TEXT("...and the driven sensor was shut down for the next session to initialize"), Seg->IsInitialized());

    USceneCaptureCubeSensor* Cube = NewObject<USceneCaptureCubeSensor>(Fx.HostActor, FName(TEXT("CubeEditor")));
    Cube->FaceResolution = 512;
    EditorEdit(Cube, FaceProp, [Cube] { Cube->FaceResolution = 10; });
    TestEqual(TEXT("the cube, out of range: the refused face resolution is put back"), Cube->FaceResolution, 512);

    DeleteOutputDir(TEXT("EditorRevert"));
    return true;
}


// ----------------------------------------------------------------------------
// SetRecommendedDefaults: refused whole mid-session; the raster through SetResolution
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSessionFixedRecommendedDefaultsTest,
    "RealisticSensors.SessionFixed.RecommendedDefaultsTakeTheOnePath", TestFlags)

bool FRSSessionFixedRecommendedDefaultsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    DeleteOutputDir(TEXT("Defaults"));
    AddExpectedErrorPlain(TEXT("SetRecommendedDefaults refused"), EAutomationExpectedErrorFlags::Contains, 2);

    // Mid-session: refused whole, each sensor exactly as it was. Every field below is set away
    // from its default first, so a partial apply shows.
    USemanticSegmentationSensor* Seg = AddSeg(Fx.HostActor, TEXT("SegDefaults"), ESensorControlMode::Group, 64, 48);
    Seg->Outputs.Reset();
    Seg->Outputs.Add(FSemanticOutputConfig(true, TEXT("only"), ESemanticOutputType::ClassID, EImageExportFormat::PNG));
    Seg->CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;
    Seg->ShowFlags.SetTemporalAA(true);
    Seg->bUsingLumen = false;

    UDVSSensor* Dvs = NewObject<UDVSSensor>(Fx.HostActor, FName(TEXT("DvsDefaults")));
    Dvs->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Dvs->GetCommonSettings().bExportFrameMetadata = false;
    Dvs->Outputs.Reset();
    Dvs->bEnableVisualizationRT = false;
    Dvs->Config.bEnableDiagnosticLog = false;
    Dvs->Config.ProcessingMode = EDVSProcessingMode::CPU;
    Dvs->Config.ReadbackMode = EDVSReadbackMode::Blocking;
    Dvs->ImageWidth = 32;
    Dvs->ImageHeight = 24;
    Fx.HostActor->AddInstanceComponent(Dvs);
    Dvs->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Dvs);

    Fx.Controller->OutputPath = OutputDir(TEXT("Defaults"));
    Fx.Controller->TickPolicy = ESensorTickPolicy::Manual;
    Fx.Controller->StartCapturing();
    if (!Seg->IsInitialized() || !Dvs->IsInitialized())
    {
        AddError(TEXT("a sensor did not initialize under this RHI -- nothing below can run."));
        Fx.Controller->StopCapturing();
        return false;
    }
    Seg->SetRecommendedDefaults();
    TestEqual(TEXT("mid-session: the raster is unchanged"), FString::Printf(TEXT("%dx%d"), Seg->ImageWidth, Seg->ImageHeight), FString(TEXT("64x48")));
    TestTrue(TEXT("...and the sensor is still initialized at it"), Seg->IsInitialized() && SizeOf(Seg->GetRenderTarget()) == TEXT("64x48"));
    TestEqual(TEXT("...its Outputs are unchanged"), Seg->Outputs.Num(), 1);
    TestEqual(TEXT("...its CaptureSource is unchanged"), static_cast<int32>(Seg->CaptureSource.GetValue()), static_cast<int32>(ESceneCaptureSource::SCS_SceneColorHDR));
    TestTrue(TEXT("...its ShowFlags are unchanged (TemporalAA still on)"), Seg->ShowFlags.TemporalAA != 0);
    TestFalse(TEXT("...bUsingLumen is unchanged"), Seg->bUsingLumen);

    Dvs->SetRecommendedDefaults();
    TestEqual(TEXT("mid-session DVS: ProcessingMode is unchanged"), static_cast<int32>(Dvs->Config.ProcessingMode), static_cast<int32>(EDVSProcessingMode::CPU));
    TestEqual(TEXT("...ReadbackMode is unchanged"), static_cast<int32>(Dvs->Config.ReadbackMode), static_cast<int32>(EDVSReadbackMode::Blocking));
    TestEqual(TEXT("...its Outputs are unchanged"), Dvs->Outputs.Num(), 0);
    TestEqual(TEXT("...its raster is unchanged"), FString::Printf(TEXT("%dx%d"), Dvs->ImageWidth, Dvs->ImageHeight), FString(TEXT("32x24")));
    Fx.Controller->StopCapturing();

    // A Manual sensor: initialized again in place, at the default raster.
    USemanticSegmentationSensor* Manual = AddSeg(Fx.HostActor, TEXT("SegDefaultsManual"), ESensorControlMode::Manual, 64, 48);
    Manual->GetCommonSettings().OutputPath = OutputDir(TEXT("Defaults"));
    Manual->Outputs.Reset();
    static_cast<ISensorInterface*>(Manual)->InitializeSensor();
    if (!Manual->IsInitialized())
    {
        AddError(TEXT("the Manual seg sensor did not initialize under this RHI."));
        return false;
    }
    Manual->SetRecommendedDefaults();
    TestEqual(TEXT("Manual: the raster is the default one"), FString::Printf(TEXT("%dx%d"), Manual->ImageWidth, Manual->ImageHeight), FString(TEXT("640x480")));
    TestTrue(TEXT("...the sensor is initialized again"), Manual->IsInitialized());
    TestEqual(TEXT("...its render target at the new size"), SizeOf(Manual->GetRenderTarget()), FString(TEXT("640x480")));
    TestEqual(TEXT("...and its default outputs are back"), Manual->Outputs.Num(), 3);

    static_cast<ISensorInterface*>(Dvs)->ShutdownSensor();

    static_cast<ISensorInterface*>(Manual)->ShutdownSensor();
    DeleteOutputDir(TEXT("Defaults"));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
