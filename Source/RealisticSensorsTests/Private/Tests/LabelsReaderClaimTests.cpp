// LabelsReaderClaimTests.cpp — a segmentation sensor's place among the world's label readers (RS ADR-0051): who holds
// one, how it is given back, and that a sensor whose start was refused writes nothing.
//
// PURPOSE
// A started sensor that reads labels is one of its world's label readers until it leaves. While one lives the world's
// data asset and tag prefix do not change (SetLabelDefinition is refused). A sensor that asks for another data asset or
// tag prefix than its world's is refused at its start: one Error, not initialized, nothing changed. Since the one-draw
// kind went (RS ADR-0052) that is the only refusal of a segmentation start; these tests were the kind claim's
// (ADR-0050) and keep what still holds of it.
//
//   Labels.Lifetime.GivenBackAtShutdown
//       a holder (a segmentation sensor with instances, or with them off) that shuts down leaves the readers: the
//       world's definition may change again.
//   Labels.Lifetime.RefusedHoldsNoClaim
//       a sensor refused for another data asset claims nothing: with the holder shut down the world has no reader, and
//       a new sensor starts and labels the mesh.
//   Labels.Lifetime.SecondWorldIndependent
//       a second world's readers are its own: its definition may change, and a sensor starts there, while a holder
//       lives in the first.
//   Labels.Lifetime.NotStarted.RescanWritesNoLabel / .AutoLabelWritesNoLabel / .DispatchedRescanWritesNoLabel
//   / .RegisterInstanceActorWritesNothing / .AssignInstanceIDsWritesNothing / .ShutdownWritesNoFile
//   / .SessionHooksWriteNoFile
//       a sensor that is not started (refused for another data asset), beside a holder, changes no mesh value (custom
//       depth, stencil, the world's instance number) and none of the holder's records, and writes no file, at each entry;
//       each with a positive control (the same call writes on a started sensor).
//   Api.StartRecording.NotInitializedSensorsListed
//       start_recording and get_recording_status name the session sensors it could not start
//       (not_initialized_sensors: a sensor refused for another data asset), not the ones it started; [] when not
//       recording.
//   Labels.Lifetime.RefusedSessionSensorHoldsNoFolder
//       a session sensor that did not start gives back the folder (and sink addresses) the session claimed for it.
//   Labels.Lifetime.GivenBackAtEndPlay
//       a holder whose actor ends play leaves the readers.
//   Labels.Lifetime.StaleHolderDropped
//       a holder destroyed without a teardown holds nothing (the readers keep it weakly).
//
// HOW TO RUN
//   See the header of WorldLabelTablesTests.cpp. Substitute the filter RealisticSensors.Labels.Lifetime.

#include "Misc/AutomationTest.h"
#include "../TestJudgesOwnLogLines.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The start refusal's Error (another data asset than the world's), and SetLabelDefinition's while a reader lives. */
    const TCHAR* const RefusedText = TEXT("is REFUSED and not initialized");
    const TCHAR* const DefinitionRefusedText = TEXT("SetLabelDefinition is REFUSED");
    /** The world's line when it numbers its instances from 1 (USensorWorldSubsystem::RenumberInstances). */
    const TCHAR* const NumberedText = TEXT("instance(s) across");

    /** A sensor's instance switch, or a start that is refused (another data asset than the world's). */
    enum class EFlavour { InstancesOff, Instances, Refused };

    /** A data asset that is not the world's: a sensor that asks for it is refused at its start. */
    USemanticPaletteAsset* OtherPalette()
    {
        return NewObject<USemanticPaletteAsset>(GetTransientPackage(), NAME_None, RF_Transient);
    }

    /** Can the world's definition change now (no label reader lives)? Asks SetLabelDefinition with the world's own
     *  asset and prefix, so nothing changes either way; a refusal logs one Error (DefinitionRefusedText). */
    bool DefinitionChangeable(USensorWorldSubsystem* WS)
    {
        FString Why;
        return WS && WS->SetLabelDefinition(WS->GetLabelPalette(), WS->GetLabelTagPrefix(), Why);
    }

    /** One labelled subject (RS_Seg=7, a class the default palette lists) and the segmentation sensors added to the
     *  fixture's host, each Manual with its own folder under Saved/RealisticSensorsTests/LabelClaim/<Name>. */
    struct FLabelClaimRig
    {
        RealisticSensorsTests::FControllerFixture& Fx;
        AStaticMeshActor* Subject = nullptr;
        UStaticMeshComponent* Mesh = nullptr;
        FString Root;
        TArray<USemanticSegmentationSensor*> Sensors;

        FLabelClaimRig(RealisticSensorsTests::FControllerFixture& InFx, const TCHAR* Name) : Fx(InFx)
        {
            Root = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                TEXT("RealisticSensorsTests"), TEXT("LabelClaim"), Name);
            IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
            Subject = Fx.World->SpawnActor<AStaticMeshActor>();
            if (Subject)
            {
                Subject->Tags.Add(FName(TEXT("RS_Seg=7")));
                Subject->Tags.Add(FName(TEXT("RS_Name=LabelClaimSubject")));
                Mesh = Subject->GetStaticMeshComponent();
            }
        }

        ~FLabelClaimRig()
        {
            for (USemanticSegmentationSensor* S : Sensors)
            {
                if (S && S->IsInitialized()) { static_cast<ISensorInterface*>(S)->ShutdownSensor(); }
            }
            IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
        }

        USensorWorldSubsystem* World() const { return Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr; }

        USemanticSegmentationSensor* Add(const TCHAR* SensorName, EFlavour Flavour)
        {
            USemanticSegmentationSensor* S = NewObject<USemanticSegmentationSensor>(Fx.HostActor, FName(SensorName));
            S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
            S->GetCommonSettings().OutputPath = Root / SensorName;   // absolute: nothing lands in the recordings root
            S->Config.bEnableInstanceOutput = Flavour != EFlavour::InstancesOff;
            if (Flavour == EFlavour::Refused)
            {
                S->Config.PaletteAsset = OtherPalette();
            }
            if (Flavour == EFlavour::InstancesOff)
            {
                S->Outputs.RemoveAll([](const FSemanticOutputConfig& O) { return O.OutputType == ESemanticOutputType::InstanceID; });
            }
            S->ImageWidth = 32;
            S->ImageHeight = 32;
            Fx.HostActor->AddInstanceComponent(S);
            S->RegisterComponent();
            Sensors.Add(S);
            return S;
        }

        static void Init(USemanticSegmentationSensor* S) { static_cast<ISensorInterface*>(S)->InitializeSensor(); }
        static void Shutdown(USemanticSegmentationSensor* S) { static_cast<ISensorInterface*>(S)->ShutdownSensor(); }

        /** Let a refused sensor start: it asks for its world's data asset again. */
        static void AskForTheWorldsAsset(USemanticSegmentationSensor* S) { S->Config.PaletteAsset = nullptr; }

        int32 Stencil() const { return Mesh ? Mesh->CustomDepthStencilValue : -1; }

        /** Every value the world keeps for the subject's mesh: the custom depth switch, the stencil, and the world's
         *  instance number (it writes no custom primitive data, RS ADR-0052). */
        FString MeshState() const
        {
            if (!Mesh) { return TEXT("<no mesh>"); }
            const UWorld* World = Mesh->GetWorld();
            const USensorWorldSubsystem* WS = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
            return FString::Printf(TEXT("depth=%d stencil=%d number=%d"), Mesh->bRenderCustomDepth ? 1 : 0,
                Mesh->CustomDepthStencilValue, WS ? static_cast<int32>(WS->InstanceIDOfMesh(Mesh)) : -1);
        }

        /** A sensor's instance records, by id. */
        static FString TablesOf(const USemanticSegmentationSensor* S)
        {
            TArray<uint32> Ids;
            S->GetInstanceMap().GetKeys(Ids);
            Ids.Sort();
            FString Out;
            for (const uint32 Id : Ids)
            {
                const FInstanceInfo& I = S->GetInstanceMap()[Id];
                Out += FString::Printf(TEXT("%u:a%u c%u %s; "), Id, I.ActorID, I.ClassID, *I.ComponentName);
            }
            return Out;
        }

        /** Every file under a sensor's own folder, deleted. */
        void DeleteFilesOf(const TCHAR* SensorName) const
        {
            IFileManager::Get().DeleteDirectory(*(Root / SensorName), /*RequireExists*/ false, /*Tree*/ true);
        }

        /** A second labelled actor (RS_Seg=7), tagged after its spawn so no rescan saw it. */
        UStaticMeshComponent* SpawnLateSubject(const TCHAR* RsName) const
        {
            AStaticMeshActor* A = Fx.World->SpawnActor<AStaticMeshActor>();
            if (!A) { return nullptr; }
            A->Tags.Add(FName(TEXT("RS_Seg=7")));
            A->Tags.Add(FName(*FString::Printf(TEXT("RS_Name=%s"), RsName)));
            return A->GetStaticMeshComponent();
        }

        /** Every file under a sensor's own folder. */
        int32 FilesOf(const TCHAR* SensorName) const
        {
            TArray<FString> Files;
            IFileManager::Get().FindFilesRecursive(Files, *(Root / SensorName), TEXT("*"), /*Files*/ true, /*Dirs*/ false);
            return Files.Num();
        }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeGivenBackAtShutdownTest,
    "RealisticSensors.Labels.Lifetime.GivenBackAtShutdown", TestFlags)

bool FRSLabelsLifetimeGivenBackAtShutdownTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(DefinitionRefusedText, EAutomationExpectedErrorFlags::Contains, 2);   // once per case
    for (const EFlavour Flavour : { EFlavour::Instances, EFlavour::InstancesOff })
    {
        RealisticSensorsTests::FControllerFixture Fx;
        FLabelClaimRig Rig(Fx, TEXT("GivenBack"));
        if (!Rig.Mesh || !Rig.World()) { AddError(TEXT("rig setup failed")); return false; }
        const TCHAR* Case = Flavour == EFlavour::Instances ? TEXT("instances") : TEXT("instances off");

        USemanticSegmentationSensor* A = Rig.Add(TEXT("SegHolder"), Flavour);
        FLabelClaimRig::Init(A);
        TestTrue(FString::Printf(TEXT("[%s] precondition: the holder starts and labels the mesh"), Case),
            A->IsInitialized() && Rig.Stencil() == 7);
        TestFalse(FString::Printf(TEXT("[%s] while it lives the world's definition does not change"), Case),
            DefinitionChangeable(Rig.World()));

        FLabelClaimRig::Shutdown(A);
        TestFalse(FString::Printf(TEXT("[%s] shut down, it is no reader"), Case), Rig.World()->IsLabelReader(A));
        TestTrue(FString::Printf(TEXT("[%s] ...so the definition may change again"), Case), DefinitionChangeable(Rig.World()));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeRefusedHoldsNoClaimTest,
    "RealisticSensors.Labels.Lifetime.RefusedHoldsNoClaim", TestFlags)

bool FRSLabelsLifetimeRefusedHoldsNoClaimTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(RefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("RefusedNoClaim"));
    if (!Rig.Mesh || !Rig.World()) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* A = Rig.Add(TEXT("SegHolder"), EFlavour::Instances);
    USemanticSegmentationSensor* B = Rig.Add(TEXT("SegRefused"), EFlavour::Refused);
    FLabelClaimRig::Init(A);
    FLabelClaimRig::Init(B);
    TestFalse(TEXT("the sensor that asks for another data asset is refused"), B->IsInitialized());
    TestFalse(TEXT("...and is no reader"), Rig.World()->IsLabelReader(B));

    FLabelClaimRig::Shutdown(A);
    TestFalse(TEXT("with the holder shut down the world has no reader: the refused one holds none"),
        Rig.World()->HasLabelReader());
    USemanticSegmentationSensor* C = Rig.Add(TEXT("SegAgain"), EFlavour::InstancesOff);
    FLabelClaimRig::Init(C);
    TestTrue(TEXT("a sensor starts beside the refused one"), C->IsInitialized());
    TestEqual(TEXT("...and the mesh carries class 7"), Rig.Stencil(), 7);
    return true;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeSecondWorldIndependentTest,
    RealisticSensorsTests::FRSJudgesOwnLogLinesTest,
    "RealisticSensors.Labels.Lifetime.SecondWorldIndependent", TestFlags)

bool FRSLabelsLifetimeSecondWorldIndependentTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(DefinitionRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    WatchRsLines();
    {
        RealisticSensorsTests::FControllerFixture FxA;
        RealisticSensorsTests::FControllerFixture FxB;
        FLabelClaimRig RigA(FxA, TEXT("WorldA"));
        FLabelClaimRig RigB(FxB, TEXT("WorldB"));
        if (!RigA.Mesh || !RigB.Mesh || !RigA.World() || !RigB.World())
        {
            AddError(TEXT("rig setup failed"));
            StopWatchingRsLines();
            return false;
        }

        USemanticSegmentationSensor* A = RigA.Add(TEXT("SegHolder"), EFlavour::Instances);
        FLabelClaimRig::Init(A);
        TestFalse(TEXT("world A: its holder keeps its definition"), DefinitionChangeable(RigA.World()));

        TestTrue(TEXT("world B: its definition may change; world A's reader is not its"), DefinitionChangeable(RigB.World()));
        USemanticSegmentationSensor* B = RigB.Add(TEXT("SegHolder"), EFlavour::Instances);
        FLabelClaimRig::Init(B);
        TestTrue(TEXT("world B: a sensor starts"), B->IsInitialized());
        TestEqual(TEXT("...and labels world B's mesh"), RigB.Stencil(), 7);
        TestEqual(TEXT("world A's mesh keeps class 7"), RigA.Stencil(), 7);
    }
    StopWatchingRsLines();
    return true;
}

// ---- A sensor that is not started writes nothing ----

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeNotStartedRescanTest,
    "RealisticSensors.Labels.Lifetime.NotStarted.RescanWritesNoLabel", TestFlags)

bool FRSLabelsLifetimeNotStartedRescanTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(RefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("NotStartedRescan"));
    if (!Rig.Mesh) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* Holder = Rig.Add(TEXT("SegHolder"), EFlavour::Instances);
    FLabelClaimRig::Init(Holder);
    USemanticSegmentationSensor* Refused = Rig.Add(TEXT("SegRefused"), EFlavour::Refused);
    FLabelClaimRig::Init(Refused);
    if (!TestTrue(TEXT("precondition: the holder is started, the other refused"),
        Holder->IsInitialized() && !Refused->IsInitialized() && Rig.Stencil() == 7)) { return false; }
    Rig.Mesh->SetCustomDepthStencilValue(0);   // what a rescan that labels would write back
    const FString Mesh = Rig.MeshState(), Tables = FLabelClaimRig::TablesOf(Holder);

    Refused->Rescan();
    TestEqual(TEXT("the refused sensor's rescan changes no mesh value"), Rig.MeshState(), Mesh);
    TestEqual(TEXT("...nor the holder's records"), FLabelClaimRig::TablesOf(Holder), Tables);
    TestEqual(TEXT("...and writes no file"), Rig.FilesOf(TEXT("SegRefused")), 0);

    // The positive control: once started, the same sensor's rescan labels (RS ADR-0051: a sensor that is not started
    // labels nothing, holder or not; Labels.Lifetime.NothingLabelledWithoutAReader).
    FLabelClaimRig::AskForTheWorldsAsset(Refused);
    FLabelClaimRig::Init(Refused);
    Rig.Mesh->SetCustomDepthStencilValue(0);
    Refused->Rescan();
    TestEqual(TEXT("started, the same rescan labels the mesh with its class"), Rig.Stencil(), 7);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeNotStartedAutoLabelTest,
    "RealisticSensors.Labels.Lifetime.NotStarted.AutoLabelWritesNoLabel", TestFlags)

bool FRSLabelsLifetimeNotStartedAutoLabelTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(RefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("NotStartedAutoLabel"));
    if (!Rig.Mesh) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* Holder = Rig.Add(TEXT("SegHolder"), EFlavour::Instances);
    FLabelClaimRig::Init(Holder);
    USemanticSegmentationSensor* Refused = Rig.Add(TEXT("SegRefused"), EFlavour::Refused);
    FLabelClaimRig::Init(Refused);
    if (!TestTrue(TEXT("precondition: the holder is started, the other refused"),
        Holder->IsInitialized() && !Refused->IsInitialized())) { return false; }
    Rig.Mesh->SetCustomDepthStencilValue(0);
    const FString Mesh = Rig.MeshState(), Tables = FLabelClaimRig::TablesOf(Holder);

    Refused->AutoLabelActorsFromTags();   // Blueprint-callable: a host labelling by hand
    TestEqual(TEXT("the refused sensor's scan changes no mesh value"), Rig.MeshState(), Mesh);
    TestEqual(TEXT("...nor the holder's records"), FLabelClaimRig::TablesOf(Holder), Tables);
    TestEqual(TEXT("...and writes no file"), Rig.FilesOf(TEXT("SegRefused")), 0);

    // The positive control: once started, the same scan labels (RS ADR-0051).
    FLabelClaimRig::AskForTheWorldsAsset(Refused);
    FLabelClaimRig::Init(Refused);
    Rig.Mesh->SetCustomDepthStencilValue(0);
    Refused->AutoLabelActorsFromTags();
    TestEqual(TEXT("started, the same scan labels the mesh with its class"), Rig.Stencil(), 7);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeNotStartedDispatchTest,
    "RealisticSensors.Labels.Lifetime.NotStarted.DispatchedRescanWritesNoLabel", TestFlags)

bool FRSLabelsLifetimeNotStartedDispatchTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(RefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("NotStartedDispatch"));
    USensorWorldSubsystem* WS = Rig.World();
    if (!Rig.Mesh || !WS) { AddError(TEXT("rig setup failed")); return false; }

    // Registered with the world's dispatch in this order: the holder is rescanned first.
    USemanticSegmentationSensor* Holder = Rig.Add(TEXT("SegHolder"), EFlavour::Instances);
    USemanticSegmentationSensor* Refused = Rig.Add(TEXT("SegRefused"), EFlavour::Refused);
    USemanticSegmentationSensor* NotYet = Rig.Add(TEXT("SegNotYet"), EFlavour::Instances);   // never started
    for (USemanticSegmentationSensor* S : { Holder, Refused, NotYet }) { FSensorInterfaceUtils::RegisterSensorWithControllers(S); }
    FLabelClaimRig::Init(Holder);
    FLabelClaimRig::Init(Refused);
    if (!TestTrue(TEXT("precondition: the holder is started and labelled the mesh, the other refused"),
        Holder->IsInitialized() && !Refused->IsInitialized() && !NotYet->IsInitialized() && Rig.Stencil() == 7)) { return false; }
    const FString Mesh = Rig.MeshState(), Tables = FLabelClaimRig::TablesOf(Holder);

    // The per-actor rescan the subsystem dispatches (a spawned actor, set_actor_tags, rescan_actor): neither the refused
    // sensor nor a sensor not yet started writes anything.
    WS->DispatchActorRescan(Rig.Subject);
    TestEqual(TEXT("a dispatched rescan leaves every mesh value as the world labelled it"), Rig.MeshState(), Mesh);
    TestEqual(TEXT("...the holder's records too"), FLabelClaimRig::TablesOf(Holder), Tables);
    TestEqual(TEXT("...and the sensors not started write no file"),
        Rig.FilesOf(TEXT("SegRefused")) + Rig.FilesOf(TEXT("SegNotYet")), 0);
    TestEqual(TEXT("...nor record anything"), Refused->GetInstanceMap().Num() + NotYet->GetInstanceMap().Num(), 0);

    // The positive control: the world labels for the holder (its class back over a cleared stencil).
    Rig.Mesh->SetCustomDepthStencilValue(0);
    WS->DispatchActorRescan(Rig.Subject);
    TestEqual(TEXT("the holder's rescan writes the class back"), Rig.Stencil(), 7);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeNotStartedRegisterTest,
    "RealisticSensors.Labels.Lifetime.NotStarted.RegisterInstanceActorWritesNothing", TestFlags)

bool FRSLabelsLifetimeNotStartedRegisterTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(RefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("NotStartedRegister"));
    if (!Rig.Mesh) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* Holder = Rig.Add(TEXT("SegHolder"), EFlavour::Instances);
    FLabelClaimRig::Init(Holder);
    USemanticSegmentationSensor* Refused = Rig.Add(TEXT("SegRefused"), EFlavour::Refused);
    FLabelClaimRig::Init(Refused);
    if (!TestTrue(TEXT("precondition: the holder is started, the other refused"),
        Holder->IsInitialized() && !Refused->IsInitialized() && Rig.Stencil() == 7)) { return false; }
    const FString Mesh = Rig.MeshState(), Tables = FLabelClaimRig::TablesOf(Holder);

    Refused->RegisterInstanceActor(Rig.Subject);   // Blueprint-callable
    TestEqual(TEXT("the refused sensor's registration changes no mesh value"), Rig.MeshState(), Mesh);
    TestEqual(TEXT("...nor the holder's records"), FLabelClaimRig::TablesOf(Holder), Tables);
    TestEqual(TEXT("...and writes no file (no instance_map.json)"), Rig.FilesOf(TEXT("SegRefused")), 0);
    TestEqual(TEXT("...and registers nothing"), Refused->GetInstanceMap().Num(), 0);

    // The positive control: the started sensor registers a late actor (its label, its record).
    UStaticMeshComponent* Late = Rig.SpawnLateSubject(TEXT("LabelClaimLate"));
    if (!TestNotNull(TEXT("precondition: a late actor"), Late)) { return false; }
    const int32 Before = Holder->GetInstanceMap().Num();
    Holder->RegisterInstanceActor(Late->GetOwner());
    TestEqual(TEXT("the started sensor labels the late actor"), Late->CustomDepthStencilValue, 7);
    TestEqual(TEXT("...and records it"), Holder->GetInstanceMap().Num(), Before + 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeNotStartedAssignTest,
    "RealisticSensors.Labels.Lifetime.NotStarted.AssignInstanceIDsWritesNothing", TestFlags)

bool FRSLabelsLifetimeNotStartedAssignTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(RefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("NotStartedAssign"));
    if (!Rig.Mesh) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* Holder = Rig.Add(TEXT("SegHolder"), EFlavour::Instances);
    FLabelClaimRig::Init(Holder);
    USemanticSegmentationSensor* Refused = Rig.Add(TEXT("SegRefused"), EFlavour::Refused);
    FLabelClaimRig::Init(Refused);
    if (!TestTrue(TEXT("precondition: the holder is started, the other refused"),
        Holder->IsInitialized() && !Refused->IsInitialized())) { return false; }
    const FString Mesh = Rig.MeshState(), Tables = FLabelClaimRig::TablesOf(Holder);

    {
        RealisticSensorsTests::FTextCapture Numbered(NumberedText);
        Refused->AssignInstanceIDs();   // Blueprint-callable
        TestEqual(TEXT("the refused sensor's assignment numbers nothing"), Numbered.Num(), 0);
    }
    TestEqual(TEXT("the refused sensor's assignment changes no mesh value"), Rig.MeshState(), Mesh);
    TestEqual(TEXT("...nor the holder's records"), FLabelClaimRig::TablesOf(Holder), Tables);
    TestEqual(TEXT("...and writes no file"), Rig.FilesOf(TEXT("SegRefused")), 0);
    TestEqual(TEXT("...and records nothing"), Refused->GetInstanceMap().Num(), 0);

    // The positive control: the started sensor's assignment numbers the meshes again from 1 (it is the only instance
    // reader), and the world's numbering line says so.
    RealisticSensorsTests::FTextCapture Numbered(NumberedText);
    Holder->AssignInstanceIDs();
    TestEqual(TEXT("the started sensor's assignment numbers the world again"), Numbered.Num(), 1);
    TestTrue(FString::Printf(TEXT("...and its mesh has a number (got %s)"), *Rig.MeshState()),
        Rig.MeshState().Contains(TEXT("number=1")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeNotStartedShutdownTest,
    "RealisticSensors.Labels.Lifetime.NotStarted.ShutdownWritesNoFile", TestFlags)

bool FRSLabelsLifetimeNotStartedShutdownTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(RefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("NotStartedShutdown"));
    if (!Rig.Mesh) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* Holder = Rig.Add(TEXT("SegHolder"), EFlavour::Instances);
    FLabelClaimRig::Init(Holder);
    USemanticSegmentationSensor* Refused = Rig.Add(TEXT("SegRefused"), EFlavour::Refused);
    FLabelClaimRig::Init(Refused);
    if (!TestTrue(TEXT("precondition: the holder is started, the other refused"),
        Holder->IsInitialized() && !Refused->IsInitialized())) { return false; }
    const FString Mesh = Rig.MeshState();

    FLabelClaimRig::Shutdown(Refused);
    TestEqual(TEXT("the refused sensor's shutdown writes no file (no instance_map.json, no sensor_config.json)"),
        Rig.FilesOf(TEXT("SegRefused")), 0);
    TestEqual(TEXT("...and changes no mesh value"), Rig.MeshState(), Mesh);

    // The positive control: a started sensor's shutdown writes its final map and config.
    Rig.DeleteFilesOf(TEXT("SegHolder"));
    FLabelClaimRig::Shutdown(Holder);
    TestTrue(TEXT("the started sensor's shutdown writes its final files"), Rig.FilesOf(TEXT("SegHolder")) > 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeNotStartedSessionHooksTest,
    "RealisticSensors.Labels.Lifetime.NotStarted.SessionHooksWriteNoFile", TestFlags)

bool FRSLabelsLifetimeNotStartedSessionHooksTest::RunTest(const FString& Parameters)
{
    // A session's start and end, called by hand on a sensor that is not started (no driver does: it opens and closes
    // only the sensors it started), write no file: no instance_map.json, no sensor_config.json.
    AddExpectedErrorPlain(RefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("NotStartedSessionHooks"));
    if (!Rig.Mesh) { AddError(TEXT("rig setup failed")); return false; }

    USemanticSegmentationSensor* Holder = Rig.Add(TEXT("SegHolder"), EFlavour::Instances);
    FLabelClaimRig::Init(Holder);
    USemanticSegmentationSensor* Refused = Rig.Add(TEXT("SegRefused"), EFlavour::Refused);
    FLabelClaimRig::Init(Refused);
    if (!TestTrue(TEXT("precondition: the holder is started, the other refused"),
        Holder->IsInitialized() && !Refused->IsInitialized())) { return false; }
    const FString Mesh = Rig.MeshState();

    static_cast<ISensorInterface*>(Refused)->OnRecordingSessionStarted();
    TestEqual(TEXT("a session start on the refused sensor writes no file"), Rig.FilesOf(TEXT("SegRefused")), 0);
    static_cast<ISensorInterface*>(Refused)->OnRecordingSessionEnded();
    TestEqual(TEXT("...nor its end"), Rig.FilesOf(TEXT("SegRefused")), 0);
    TestEqual(TEXT("...and the mesh is as it was"), Rig.MeshState(), Mesh);

    // The positive control: the started sensor's session end writes its final map.
    Rig.DeleteFilesOf(TEXT("SegHolder"));
    static_cast<ISensorInterface*>(Holder)->OnRecordingSessionEnded();
    TestTrue(TEXT("the started sensor's session end writes its final files"), Rig.FilesOf(TEXT("SegHolder")) > 0);
    return true;
}

// ---- A world session says which of its sensors it could not start ----

namespace
{
    /** A World-mode segmentation sensor with instances on its own named host, registered with the world recorder;
     *  bRefused: it asks for another data asset than the world's. A labelled subject beside it is the rig's. */
    USemanticSegmentationSensor* AddWorldSeg(USensorWorldSubsystem* WS, const TCHAR* HostName, const TCHAR* Name, bool bRefused)
    {
        FActorSpawnParameters P;
        P.Name = FName(HostName);
        AActor* Host = WS->GetWorld()->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        if (!Host) { return nullptr; }
        USemanticSegmentationSensor* S = NewObject<USemanticSegmentationSensor>(Host, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::World;
        S->Config.bEnableInstanceOutput = true;
        if (bRefused)
        {
            S->Config.PaletteAsset = OtherPalette();
        }
        S->ImageWidth = 32;
        S->ImageHeight = 32;
        Host->AddInstanceComponent(S);
        S->RegisterComponent();
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    }

    /** A reply's not_initialized_sensors, joined; "<absent>" when the reply has none. */
    FString NotInitializedOf(const TSharedPtr<FJsonObject>& Reply)
    {
        const TArray<TSharedPtr<FJsonValue>>* Ids = nullptr;
        if (!Reply.IsValid() || !Reply->TryGetArrayField(TEXT("not_initialized_sensors"), Ids)) { return TEXT("<absent>"); }
        TArray<FString> Out;
        for (const TSharedPtr<FJsonValue>& V : *Ids) { Out.Add(V.IsValid() ? V->AsString() : TEXT("<null>")); }
        return FString::Join(Out, TEXT(","));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSApiStartRecordingNotInitializedListedTest,
    "RealisticSensors.Api.StartRecording.NotInitializedSensorsListed", TestFlags)

bool FRSApiStartRecordingNotInitializedListedTest::RunTest(const FString& Parameters)
{
    // start_recording and get_recording_status name the session's sensors it could not start (a segmentation sensor
    // refused for another data asset than the world's, here), and not the ones it started; always present, [] when none.
    AddExpectedErrorPlain(RefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("NotInitializedListed"));
    USensorWorldSubsystem* WS = Rig.World();
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Rig.Mesh || !WS || !Api) { AddError(TEXT("rig setup failed")); return false; }

    int32 Code = 0;
    FString Msg;
    const TSharedPtr<FJsonObject> Idle = Api->InvokeMethod(TEXT("get_recording_status"), MakeShared<FJsonObject>(), Code, Msg);
    TestEqual(TEXT("not recording: get_recording_status lists none"), NotInitializedOf(Idle), FString());

    USemanticSegmentationSensor* Holder = AddWorldSeg(WS, TEXT("NotInitHost_A"), TEXT("SegHolder"), /*bRefused*/ false);
    USemanticSegmentationSensor* Refused = AddWorldSeg(WS, TEXT("NotInitHost_B"), TEXT("SegRefused"), /*bRefused*/ true);
    if (!Holder || !Refused) { AddError(TEXT("hosts did not spawn")); return false; }

    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("session_name"), TEXT("NotInitializedListed"));
    P->SetStringField(TEXT("mode"), TEXT("Manual"));
    P->SetStringField(TEXT("output_path"), TEXT("RealisticSensorsTests"));
    const TSharedPtr<FJsonObject> Started = Api->InvokeMethod(TEXT("start_recording"), P, Code, Msg);
    if (!TestTrue(FString::Printf(TEXT("the session started (%d %s)"), Code, *Msg), Started.IsValid())) { return false; }
    TestTrue(TEXT("precondition: one sensor started, the one with another data asset was refused"),
        Holder->IsInitialized() && !Refused->IsInitialized());
    TestEqual(TEXT("start_recording names the refused sensor, and only it"), NotInitializedOf(Started),
        FString(TEXT("NotInitHost_B::SegRefused")));
    const TSharedPtr<FJsonObject> Status = Api->InvokeMethod(TEXT("get_recording_status"), MakeShared<FJsonObject>(), Code, Msg);
    TestEqual(TEXT("so does get_recording_status"), NotInitializedOf(Status), FString(TEXT("NotInitHost_B::SegRefused")));

    WS->StopRecording();
    static_cast<ISensorInterface*>(Holder)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")),
        TEXT("NotInitializedListed")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeRefusedSessionSensorHoldsNoFolderTest,
    "RealisticSensors.Labels.Lifetime.RefusedSessionSensorHoldsNoFolder", TestFlags)

bool FRSLabelsLifetimeRefusedSessionSensorHoldsNoFolderTest::RunTest(const FString& Parameters)
{
    // A session sensor that did not initialize gives back the folder (and sink addresses) the session claimed for it:
    // it writes nothing there, so another owner's sensor may.
    AddExpectedErrorPlain(RefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("RefusedHoldsNoFolder"));
    USensorWorldSubsystem* WS = Rig.World();
    if (!Rig.Mesh || !WS) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* Holder = AddWorldSeg(WS, TEXT("NoFolderHost_A"), TEXT("SegHolder"), /*bRefused*/ false);
    USemanticSegmentationSensor* Refused = AddWorldSeg(WS, TEXT("NoFolderHost_B"), TEXT("SegRefused"), /*bRefused*/ true);
    if (!Holder || !Refused) { AddError(TEXT("hosts did not spawn")); return false; }

    TestTrue(TEXT("the session started"), WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("RefusedHoldsNoFolder"), TEXT("RealisticSensorsTests")));
    TestTrue(TEXT("precondition: one sensor started, the one with another data asset was refused"),
        Holder->IsInitialized() && !Refused->IsInitialized());
    TestTrue(TEXT("the started sensor holds its folder"), WS->GetExportClaims()->GetKeysHeldBy(Holder).Num() > 0);
    TestEqual(TEXT("the refused one holds nothing"), WS->GetExportClaims()->GetKeysHeldBy(Refused).Num(), 0);

    WS->StopRecording();
    static_cast<ISensorInterface*>(Holder)->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")),
        TEXT("RefusedHoldsNoFolder")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// ---- The reader's leave, by every way out ----

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeGivenBackAtEndPlayTest,
    "RealisticSensors.Labels.Lifetime.GivenBackAtEndPlay", TestFlags)

bool FRSLabelsLifetimeGivenBackAtEndPlayTest::RunTest(const FString& Parameters)
{
    // A holder whose actor ends play leaves the readers (EndPlay -> ShutdownSensor -> TeardownSensor).
    AddExpectedErrorPlain(DefinitionRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FLabelClaimRig Rig(Fx, TEXT("GivenBackAtEndPlay"));
    if (!Rig.Mesh || !Rig.World()) { AddError(TEXT("rig setup failed")); return false; }
    AActor* Own = Fx.World->SpawnActor<AActor>();
    if (!Own) { AddError(TEXT("could not spawn the holder's actor")); return false; }
    USemanticSegmentationSensor* Holder = NewObject<USemanticSegmentationSensor>(Own, FName(TEXT("SegHolder")));
    Holder->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Holder->GetCommonSettings().OutputPath = Rig.Root / TEXT("SegHolder");
    Holder->Config.bEnableInstanceOutput = true;
    Holder->ImageWidth = 32;
    Holder->ImageHeight = 32;
    Own->AddInstanceComponent(Holder);
    Holder->RegisterComponent();
    Own->DispatchBeginPlay();
    FLabelClaimRig::Init(Holder);
    if (!TestTrue(TEXT("precondition: the holder started"), Holder->IsInitialized())) { return false; }
    TestFalse(TEXT("precondition: while it lives the definition does not change"), DefinitionChangeable(Rig.World()));

    Own->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
    TestFalse(TEXT("precondition: EndPlay shut it down"), Holder->IsInitialized());
    TestFalse(TEXT("after EndPlay it is no reader"), Rig.World()->IsLabelReader(Holder));
    TestTrue(TEXT("...and the definition may change again"), DefinitionChangeable(Rig.World()));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsLifetimeStaleHolderDroppedTest,
    "RealisticSensors.Labels.Lifetime.StaleHolderDropped", TestFlags)

bool FRSLabelsLifetimeStaleHolderDroppedTest::RunTest(const FString& Parameters)
{
    // A holder destroyed without a teardown holds nothing: the readers keep it weakly, and a destroyed object is
    // dropped at the next look (a raw pointer would hold the world's definition for good).
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    AddExpectedErrorPlain(DefinitionRefusedText, EAutomationExpectedErrorFlags::Contains, 1);
    UObject* Gone = NewObject<UStaticMeshComponent>(GetTransientPackage());
    UObject* Next = NewObject<UStaticMeshComponent>(GetTransientPackage());
    FString Refusal;
    TestTrue(TEXT("precondition: the first claim is granted"), WS->AddLabelReader(Gone, ERsLabelReaderUse::Instances, nullptr, FString(), Refusal));
    TestTrue(TEXT("...and held"), WS->HasLabelReader());
    TestFalse(TEXT("precondition: the definition does not change while it lives"), DefinitionChangeable(WS));
    Gone->MarkAsGarbage();
    TestFalse(TEXT("a destroyed holder holds nothing"), WS->HasLabelReader());
    TestTrue(TEXT("...so the definition may change"), DefinitionChangeable(WS));
    TestTrue(TEXT("...and the next reader is granted"), WS->AddLabelReader(Next, ERsLabelReaderUse::ClassOnly, nullptr, FString(), Refusal));
    WS->RemoveLabelReader(Next);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
