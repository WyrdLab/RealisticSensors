// SensorApiOutputRootsTests.cpp — where an RPC caller may write (testbed 2.3, owner's decision 1; 1.5
// review F11(c)). start_recording's and attach_controller's output_path must resolve inside one of the
// subsystem's OutputRoots (default: the project's Saved/ only); a relative one resolves under the first
// root; UNC and device paths are refused before anything normalises them. Before 2.3 an absolute
// output_path was used as it was, so a caller could write anywhere, an SMB share included.
//
// Resolve: the rule itself, USensorApiSubsystem::ResolveRpcOutputPath, on explicit roots.
// RpcRefusals: the two methods on the wire — a refusal is -32602 with data {reason: output_path_refused,
// field: output_path}, creates nothing and leaves a running session recording; an allowed relative path
// lands under the first root.
// AttachSensorController: the controller attach_sensor makes for a Group sensor writes under the first root too,
// as attach_controller's default does, so a later attach_controller of its name with no output_path is that
// controller (it held the relative "RealisticSensors", resolved against Saved/ whatever the roots said).
#include "Misc/AutomationTest.h"
#include "../TestRpcHelpers.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags RootsTestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The project's Saved/ folder, absolute, without a trailing separator. */
    FString SavedDir()
    {
        FString Dir = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir());
        FPaths::NormalizeDirectoryName(Dir);
        return Dir;
    }

    /** A test root under Saved/RealisticSensorsTests. */
    FString TestRoot(const TCHAR* Name)
    {
        return SavedDir() + TEXT("/RealisticSensorsTests/") + Name;
    }

    /** One call on the wire, params built as a JSON object (paths hold backslashes). */
    RealisticSensorsTests::FRpcReply Call(USensorApiSubsystem* Api, const TCHAR* Method, const TSharedRef<FJsonObject>& Params)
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

    TSharedRef<FJsonObject> StartParams(const FString& OutputPath, const TCHAR* SessionName)
    {
        TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("mode"), TEXT("Manual"));
        P->SetStringField(TEXT("session_name"), SessionName);
        P->SetStringField(TEXT("output_path"), OutputPath);
        P->SetBoolField(TEXT("force"), true);
        return P;
    }

    FString ResultString(const RealisticSensorsTests::FRpcReply& R, const TCHAR* Key)
    {
        const TSharedPtr<FJsonObject>* Result = nullptr;
        FString S = TEXT("<none>");
        if (R.Body.IsValid() && R.Body->TryGetObjectField(TEXT("result"), Result)) { (*Result)->TryGetStringField(Key, S); }
        return S;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiOutputRootsResolveTest,
    "RealisticSensors.Api.OutputRoots.Resolve",
    RootsTestFlags)
bool FRsApiOutputRootsResolveTest::RunTest(const FString& Parameters)
{
    const FString RootA = TestRoot(TEXT("RootA"));
    const FString RootB = TestRoot(TEXT("RootB"));
    auto Allowed = [this](const TCHAR* What, const FString& Path, const TArray<FString>& Roots, const FString& Want)
    {
        FString Out, Why;
        const bool bOk = USensorApiSubsystem::ResolveRpcOutputPath(Path, Roots, Out, Why);
        TestTrue(FString::Printf(TEXT("%s: allowed ('%s': %s)"), What, *Path, *Why), bOk);
        TestTrue(FString::Printf(TEXT("%s: resolves to '%s' (got '%s')"), What, *Want, *Out), FPaths::IsSamePath(Out, Want));
    };
    auto Refused = [this](const TCHAR* What, const FString& Path, const TArray<FString>& Roots)
    {
        FString Out = TEXT("stale"), Why;
        const bool bOk = USensorApiSubsystem::ResolveRpcOutputPath(Path, Roots, Out, Why);
        TestFalse(FString::Printf(TEXT("%s: refused ('%s' resolved to '%s')"), What, *Path, *Out), bOk);
        TestTrue(FString::Printf(TEXT("%s: says why"), What), !Why.IsEmpty());
        TestTrue(FString::Printf(TEXT("%s: no path when refused"), What), Out.IsEmpty());
    };

    // The default: the project's Saved/ only, and a relative path resolves there (as before 2.3).
    Allowed(TEXT("default roots, relative"), TEXT("RealisticSensors"), {}, SavedDir() + TEXT("/RealisticSensors"));
    Allowed(TEXT("default roots, absolute inside Saved"), SavedDir() + TEXT("/RealisticSensors/X"), {},
            SavedDir() + TEXT("/RealisticSensors/X"));
    Refused(TEXT("default roots, the project's Config"), FPaths::ConvertRelativePathToFull(FPaths::ProjectConfigDir()), {});

    // A relative path resolves under the first root.
    Allowed(TEXT("relative under the root"), TEXT("Sess"), { RootA }, RootA + TEXT("/Sess"));
    Allowed(TEXT("relative with a harmless .."), TEXT("Sess/../Other"), { RootA }, RootA + TEXT("/Other"));
    Allowed(TEXT("'.' is the root"), TEXT("."), { RootA }, RootA);
    Refused(TEXT("relative .. escape"), TEXT("../RootB"), { RootA });
    Refused(TEXT("relative .. escape, deeper"), TEXT("Sess/../../.."), { RootA });

    // Absolute: inside, outside, and the escapes.
    Allowed(TEXT("absolute inside"), RootA + TEXT("/Sess"), { RootA }, RootA + TEXT("/Sess"));
    Allowed(TEXT("absolute: the root itself"), RootA, { RootA }, RootA);
    Allowed(TEXT("absolute with backslashes"), RootA.Replace(TEXT("/"), TEXT("\\")) + TEXT("\\Sess"), { RootA },
            RootA + TEXT("/Sess"));
    Refused(TEXT("absolute outside"), RootB + TEXT("/Sess"), { RootA });
    Refused(TEXT("absolute .. escape"), RootA + TEXT("/../RootB/Sess"), { RootA });
    Refused(TEXT("absolute .. escape with '.'"), RootA + TEXT("/./../RootB"), { RootA });
    Refused(TEXT("a sibling that starts with the root's name"), RootA + TEXT("Evil/Sess"), { RootA });
    Refused(TEXT("a drive root"), TEXT("C:/"), { RootA });
    Refused(TEXT("a drive-relative path"), TEXT("C:Sess"), { RootA });
    // On the root's own drive too: Windows reads it against that drive's current folder, which may be anywhere.
    Refused(TEXT("a drive-relative path on the root's drive"), RootA.Left(2) + TEXT("Sess"), { RootA });
    Refused(TEXT("a drive-relative path on the root's drive, naming the root's own folders"),
            RootA.Left(2) + RootA.Mid(3) + TEXT("/Sess"), { RootA });

    // A folder below the root that Windows would read as another: '.. ' climbs out once the trailing
    // space is dropped; ':' names a stream; a device name is a device.
    Refused(TEXT("'.. ' (trailing space)"), RootA + TEXT("/.. /RootB"), { RootA });
    Refused(TEXT("'x.' (trailing dot)"), RootA + TEXT("/x./y"), { RootA });
    Refused(TEXT("'a:b' (a stream)"), RootA + TEXT("/a:b"), { RootA });
    Refused(TEXT("'CON' (a device)"), RootA + TEXT("/CON"), { RootA });
    Refused(TEXT("relative '...'"), TEXT("..."), { RootA });

    // UNC and device paths, both separator spellings, refused before any normalising.
    for (const TCHAR* Unc : { TEXT("\\\\host\\share\\x"), TEXT("//host/share/x"), TEXT("\\/host/share"), TEXT("/\\host\\share"),
                              TEXT("\\\\.\\C:\\x"), TEXT("\\\\?\\C:\\x"), TEXT("//./C:/x"), TEXT("//?/C:/x"),
                              TEXT("\\\\?\\UNC\\host\\share") })
    {
        Refused(*FString::Printf(TEXT("UNC / device path '%s'"), Unc), Unc, { RootA });
        Refused(*FString::Printf(TEXT("UNC / device path '%s' under the default roots"), Unc), Unc, {});
    }

    // The NT object-manager spelling '\??\' starts with ONE separator, so it is not caught as a device path up
    // front; it never resolves inside a root either, not even when it names one.
    for (const FString& Nt : { FString(TEXT("\\??\\C:\\x")), TEXT("\\??\\") + RootA.Replace(TEXT("/"), TEXT("\\")) + TEXT("\\Sess"),
                               TEXT("/?") TEXT("?/") + RootA + TEXT("/Sess") })
    {
        Refused(*FString::Printf(TEXT("NT path '%s'"), *Nt), Nt, { RootA });
        Refused(*FString::Printf(TEXT("NT path '%s' under the default roots"), *Nt), Nt, {});
    }

    // Two roots: relative under the FIRST; absolute inside either.
    Allowed(TEXT("two roots, relative under the first"), TEXT("Sess"), { RootB, RootA }, RootB + TEXT("/Sess"));
    Allowed(TEXT("two roots, absolute in the second"), RootA + TEXT("/Sess"), { RootB, RootA }, RootA + TEXT("/Sess"));
    Allowed(TEXT("two roots, absolute .. from one into the other"), RootA + TEXT("/../RootB/Sess"), { RootA, RootB },
            RootB + TEXT("/Sess"));
    Refused(TEXT("two roots, outside both"), TestRoot(TEXT("RootC")), { RootA, RootB });

    // A root with and without a trailing separator is one root.
    for (const FString& Spelled : { RootA + TEXT("/"), RootA + TEXT("\\"), RootA.Replace(TEXT("/"), TEXT("\\")) })
    {
        Allowed(*FString::Printf(TEXT("root '%s', relative"), *Spelled), TEXT("Sess"), { Spelled }, RootA + TEXT("/Sess"));
        Allowed(*FString::Printf(TEXT("root '%s', absolute"), *Spelled), RootA + TEXT("/Sess"), { Spelled }, RootA + TEXT("/Sess"));
        Refused(*FString::Printf(TEXT("root '%s', a sibling"), *Spelled), RootA + TEXT("Evil"), { Spelled });
    }

    // A relative root is relative to the project folder.
    Allowed(TEXT("a root relative to the project folder"), TEXT("Sess"), { TEXT("Saved/RealisticSensorsTests/RootA") },
            RootA + TEXT("/Sess"));

#if PLATFORM_WINDOWS
    // Windows paths ignore case: C:\Out and c:\out are one folder.
    const FString Upper = RootA.ToUpper().Replace(TEXT("/"), TEXT("\\"));
    Allowed(TEXT("case: an upper-case root, a lower-case path"), RootA.ToLower() + TEXT("/sess"), { Upper },
            RootA + TEXT("/Sess"));
#endif
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiOutputRootsRpcRefusalsTest,
    "RealisticSensors.Api.OutputRoots.RpcRefusals",
    RootsTestFlags)
bool FRsApiOutputRootsRpcRefusalsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    const FString RootA = TestRoot(TEXT("RpcRootA"));
    const FString Outside = TestRoot(TEXT("RpcOutside"));
    IFileManager::Get().DeleteDirectory(*RootA, false, true);
    IFileManager::Get().DeleteDirectory(*Outside, false, true);
    Api->OutputRoots = { RootA };

    // Allowed: relative, under the first root.
    RealisticSensorsTests::FRpcReply R = Call(Api, TEXT("start_recording"), StartParams(TEXT("Sess"), TEXT("RootsOk")));
    TestTrue(FString::Printf(TEXT("a relative output_path starts (%d %s)"), R.ErrorCode(), *R.ErrorMessage()), WS->IsRecording());
    TestTrue(FString::Printf(TEXT("...under the first root (output_path '%s')"), *ResultString(R, TEXT("output_path"))),
             FPaths::IsSamePath(ResultString(R, TEXT("output_path")), RootA + TEXT("/Sess/RootsOk")));
    const FString Running = WS->GetCurrentSession().OutputPath;

    // Refused: outside the roots, UNC, device. Each: -32602 output_path_refused, nothing created, the running
    // session still recording into its folder.
    struct FCase { const TCHAR* What; FString Path; };
    const FCase Cases[] = {
        { TEXT("absolute outside the roots"), Outside },
        { TEXT("relative .. escape"), TEXT("../RpcOutside") },
        // NOTE: a loopback host and a share that does not exist: should the refusal fail, the server
        // asks this machine's own SMB server, which says no at once, never a host on the network.
        { TEXT("UNC, backslashes"), TEXT("\\\\127.0.0.1\\rs-no-such-share\\RS") },
        { TEXT("UNC, slashes"), TEXT("//127.0.0.1/rs-no-such-share/RS") },
        { TEXT("device path"), TEXT("\\\\?\\") + Outside.Replace(TEXT("/"), TEXT("\\")) },
    };
    for (const FCase& C : Cases)
    {
        R = Call(Api, TEXT("start_recording"), StartParams(C.Path, TEXT("RootsRefused")));
        TestEqual(FString::Printf(TEXT("start_recording, %s: -32602 (%s)"), C.What, *R.ErrorMessage()), R.ErrorCode(), -32602);
        TestEqual(FString::Printf(TEXT("start_recording, %s: data.reason"), C.What), R.ErrorDataString(TEXT("reason")),
                  FString(TEXT("output_path_refused")));
        TestEqual(FString::Printf(TEXT("start_recording, %s: data.field"), C.What), R.ErrorDataString(TEXT("field")),
                  FString(TEXT("output_path")));
        TestTrue(FString::Printf(TEXT("start_recording, %s: the running session still records"), C.What),
                 WS->IsRecording() && WS->GetCurrentSession().OutputPath == Running);
    }
    TestFalse(TEXT("nothing was created outside the roots"), IFileManager::Get().DirectoryExists(*Outside));

    // attach_controller: the same rule, and no controller is made.
    const int32 Before = [&]() { TArray<USensorController*> C; Fx.HostActor->GetComponents(C); return C.Num(); }();
    for (const FCase& C : Cases)
    {
        TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Fx.HostActor->GetName());
        P->SetStringField(TEXT("name"), TEXT("RootsCtl"));
        P->SetStringField(TEXT("output_path"), C.Path);
        P->SetBoolField(TEXT("auto_start"), false);
        R = Call(Api, TEXT("attach_controller"), P);
        TestEqual(FString::Printf(TEXT("attach_controller, %s: -32602 (%s)"), C.What, *R.ErrorMessage()), R.ErrorCode(), -32602);
        TestEqual(FString::Printf(TEXT("attach_controller, %s: data.reason"), C.What), R.ErrorDataString(TEXT("reason")),
                  FString(TEXT("output_path_refused")));
        TestEqual(FString::Printf(TEXT("attach_controller, %s: data.field"), C.What), R.ErrorDataString(TEXT("field")),
                  FString(TEXT("output_path")));
    }
    const int32 After = [&]() { TArray<USensorController*> C; Fx.HostActor->GetComponents(C); return C.Num(); }();
    TestEqual(TEXT("attach_controller made no controller for a refused path"), After, Before);
    TestFalse(TEXT("still nothing outside the roots"), IFileManager::Get().DirectoryExists(*Outside));

    WS->StopRecording();
    Api->OutputRoots.Reset();
    IFileManager::Get().DeleteDirectory(*RootA, false, true);
    IFileManager::Get().DeleteDirectory(*Outside, false, true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRsApiOutputRootsAttachSensorControllerTest,
    "RealisticSensors.Api.OutputRoots.AttachSensorController",
    RootsTestFlags)
bool FRsApiOutputRootsAttachSensorControllerTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    AActor* Host = Fx.World->SpawnActor<AStaticMeshActor>();   // no controller yet; attach needs a root component
    if (!Host) { AddError(TEXT("could not spawn the host")); return false; }
    const FString Root = TestRoot(TEXT("CtlRoot"));
    Api->OutputRoots = { Root };

    TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("actor_id"), Host->GetName());
    P->SetStringField(TEXT("type_name"), TEXT("SceneCaptureSensor"));
    P->SetStringField(TEXT("name"), TEXT("CtlRgb"));
    P->SetStringField(TEXT("control_mode"), TEXT("Group"));
    RealisticSensorsTests::FRpcReply R = Call(Api, TEXT("attach_sensor"), P);
    const FString ControllerId = ResultString(R, TEXT("controller_id"));
    TArray<USensorController*> Controllers;
    Host->GetComponents(Controllers);
    if (!TestEqual(FString::Printf(TEXT("attach_sensor made one controller (%d %s; %s)"), R.ErrorCode(), *R.ErrorMessage(), *ControllerId),
                   Controllers.Num(), 1))
    {
        Api->OutputRoots.Reset();
        return false;
    }
    TestTrue(FString::Printf(TEXT("its OutputPath is under the first root ('%s')"), *Controllers[0]->OutputPath),
             FPaths::IsSamePath(Controllers[0]->OutputPath, Root + TEXT("/RealisticSensors")));

    // attach_controller of that name, asking for no output_path: the same folder, so that controller.
    TSharedRef<FJsonObject> C = MakeShared<FJsonObject>();
    C->SetStringField(TEXT("actor_id"), Host->GetName());
    C->SetStringField(TEXT("name"), Controllers[0]->GetName());
    R = Call(Api, TEXT("attach_controller"), C);
    TestEqual(FString::Printf(TEXT("attach_controller of its name returns it (%d %s)"), R.ErrorCode(), *R.ErrorMessage()),
              ResultString(R, TEXT("controller_id")), ControllerId);

    for (USensorController* Ctl : Controllers) { Ctl->StopCapturing(); }
    Api->OutputRoots.Reset();
    IFileManager::Get().DeleteDirectory(*Root, false, true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
