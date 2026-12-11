// WorldLabelTablesTests.cpp — the world's label tables (RS ADR-0051): what each stencil value a mesh can show stands for.
//
// PURPOSE
// The engine has ONE custom-stencil buffer, and one kind of number rests in it that is not a class: thermal's private
// number for a mesh with a per-actor override (an instance number is only lent inside a capture, RS ADR-0052). The
// world hands it out, so it says what it stands for: USensorWorldSubsystem::GetLabelTables, built from its records
// when a label or a number changes, never per frame, and copied by every segmentation frame at its capture. These replace the
// stencil-remap registry, which thermal filled by declaration and segmentation read per capture. What they pin is
// the property that registry existed for: a value is translated only where the world handed it out, and the
// translation goes when the number is given back.
//
//   Labels.Tables.PrivateNumberReadsItsClass
//       a private number reads as its mesh's class, in the world's tables and in a segmentation frame's copy of them.
//   Labels.Tables.ThermalOnlyMeshReadsUnlabelled
//       a private number on a mesh with only a thermal override reads as class 0 (unlabelled).
//   Labels.Tables.ClassNumberIsItself
//       every value the world did not hand out reads as itself, with no owner, beside a private number (which reads
//       as its mesh's class, owned by its actor) and a segmentation sensor with instances.
//   Labels.Tables.ZeroIsUnlabelled
//       0 reads as class 0, with no reader and beside a segmentation sensor with instances.
//   Labels.Tables.ReleasedNumberIsItselfAgain
//       a private number given back (its thermal sensor's leave) reads as itself again.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -nosplash -nopause -log \
//     -ExecCmds="Automation RunTests RealisticSensors.Labels.Tables" \
//     -testexit="Automation Test Queue Empty" -ReportOutputPath=<dir>
//
// NOT `-run=Automation`. That form is in most UE documentation and FAILS on this install
// with "AutomationCommandlet looked like a commandlet, but we could not find the class"
// — measured 2026-08-05. Use the ExecCmds + testexit form above.
//
// Results go to <dir>/index.json, NOT to stdout (stdout is empty). That file is UTF-8
// WITH BOM: json.load() throws unless you open it with encoding='utf-8-sig'.
//
// READING THE REPORT: a test whose fixture cannot reach the subsystem fails with a FIXTURE
// error (RealisticSensorsTests::GetSensorWorldSubsystemOrFail); it never passes having checked nothing.
//
// Do NOT assert zero warnings outright: tests that exercise a warning-emitting path legitimately
// produce them, and a rule that fires on every run stops being read. Tests that expect a warning
// declare it with AddExpectedError, which keeps it out of the report — so an UNDECLARED warning
// is the thing worth reacting to.

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Engine/StaticMeshActor.h"
#include "LiDARSensors/LiDARSensor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A world with a LiDAR reader and one actor per tag list; sensors are Manual and shut down at the end. */
    struct FTablesRig
    {
        RealisticSensorsTests::FControllerFixture Fx;
        USensorWorldSubsystem* WS = nullptr;
        TArray<UObject*> Sensors;

        FTablesRig() { WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr; }
        ~FTablesRig()
        {
            for (UObject* S : Sensors)
            {
                ISensorInterface* Life = Cast<ISensorInterface>(S);
                if (IsValid(S) && Life && Life->IsInitialized()) { Life->ShutdownSensor(); }
            }
        }

        UStaticMeshComponent* Spawn(std::initializer_list<const TCHAR*> Tags)
        {
            AStaticMeshActor* A = Fx.World->SpawnActor<AStaticMeshActor>();
            if (!A) { return nullptr; }
            for (const TCHAR* T : Tags) { A->Tags.Add(FName(T)); }
            return A->GetStaticMeshComponent();
        }

        template <typename T>
        T* Start(const TCHAR* Name, TFunctionRef<void(T&)> Setup)
        {
            T* S = NewObject<T>(Fx.HostActor, FName(Name));
            S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
            S->GetCommonSettings().OutputPath = FString(TEXT("RealisticSensorsTests/LabelTables/")) + Name;
            Setup(*S);
            Fx.HostActor->AddInstanceComponent(S);
            S->RegisterComponent();
            Sensors.Add(S);
            static_cast<ISensorInterface*>(S)->InitializeSensor();
            return S;
        }

        ULiDARSensor* StartLidar()
        {
            return Start<ULiDARSensor>(TEXT("Lidar"), [](ULiDARSensor& L) { L.bShowScanPreview = false; L.LabelConfig.bEnableSemanticLabels = true; });
        }

        UThermalSensor* StartThermal()
        {
            return Start<UThermalSensor>(TEXT("Thermal"), [](UThermalSensor& T)
            {
                T.Config.SourceMode = EThermalSourceMode::Stencil;
                T.ImageWidth = 32;
                T.ImageHeight = 32;
            });
        }

        USemanticSegmentationSensor* StartWithInstances()
        {
            return Start<USemanticSegmentationSensor>(TEXT("Seg"), [](USemanticSegmentationSensor& S)
            {
                S.Config.bEnableInstanceOutput = true;
                S.ImageWidth = 32;
                S.ImageHeight = 32;
            });
        }

        static void Shutdown(UObject* S) { static_cast<ISensorInterface*>(Cast<ISensorInterface>(S))->ShutdownSensor(); }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelTablesPrivateReadsClassTest,
    "RealisticSensors.Labels.Tables.PrivateNumberReadsItsClass", TestFlags)

bool FRSLabelTablesPrivateReadsClassTest::RunTest(const FString& Parameters)
{
    FTablesRig Rig;
    UStaticMeshComponent* Hot = Rig.Spawn({ TEXT("RS_Seg=7"), TEXT("RS_Thermal=45") });
    if (!Rig.WS || !Hot) { AddError(TEXT("rig setup failed")); return false; }
    Rig.StartThermal();
    const int32 P = Hot->CustomDepthStencilValue;
    if (!TestTrue(FString::Printf(TEXT("precondition: a private number (%d)"), P), Hot->bRenderCustomDepth && P > 28)) { return false; }
    TestEqual(TEXT("the world's tables read the private number as the mesh's class"),
        static_cast<int32>(Rig.WS->GetLabelTables().ClassOfStencil[P]), 7);

    USemanticSegmentationSensor* Seg = Rig.Start<USemanticSegmentationSensor>(TEXT("Seg"), [](USemanticSegmentationSensor& S)
    {
        S.Config.bEnableInstanceOutput = false;
        S.ImageWidth = 32;
        S.ImageHeight = 32;
    });
    FSegFrameTables Frame;
    Seg->BuildFrameTables(Frame);
    TestEqual(TEXT("a segmentation frame's copy says the same"), static_cast<int32>(Frame.ClassOfStencil[P]), 7);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelTablesThermalOnlyTest,
    "RealisticSensors.Labels.Tables.ThermalOnlyMeshReadsUnlabelled", TestFlags)

bool FRSLabelTablesThermalOnlyTest::RunTest(const FString& Parameters)
{
    FTablesRig Rig;
    UStaticMeshComponent* Cold = Rig.Spawn({ TEXT("RS_Thermal=30") });
    if (!Rig.WS || !Cold) { AddError(TEXT("rig setup failed")); return false; }
    Rig.StartThermal();
    const int32 Q = Cold->CustomDepthStencilValue;
    if (!TestTrue(FString::Printf(TEXT("precondition: a private number on a thermal-only mesh (%d)"), Q), Cold->bRenderCustomDepth && Q > 28))
    {
        return false;
    }
    TestEqual(TEXT("it reads as class 0: the mesh is unlabelled"), static_cast<int32>(Rig.WS->GetLabelTables().ClassOfStencil[Q]), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelTablesClassIsItselfTest,
    "RealisticSensors.Labels.Tables.ClassNumberIsItself", TestFlags)

bool FRSLabelTablesClassIsItselfTest::RunTest(const FString& Parameters)
{
    FTablesRig Rig;
    UStaticMeshComponent* Hot = Rig.Spawn({ TEXT("RS_Seg=7"), TEXT("RS_Thermal=45") });
    UStaticMeshComponent* A = Rig.Spawn({ TEXT("RS_Seg=8") });
    UStaticMeshComponent* B = Rig.Spawn({ TEXT("RS_Seg=9") });
    if (!Rig.WS || !Hot || !A || !B) { AddError(TEXT("rig setup failed")); return false; }
    Rig.StartWithInstances();
    Rig.StartThermal();
    // Handed out: Hot's private number, which the world's record holds. The meshes with instances rest on their
    // classes (RS ADR-0052: no instance number rests in a stencil).
    const FRsMeshLabel* HotRec = Rig.WS->FindMeshLabel(Hot);
    if (!TestTrue(TEXT("precondition: a private number, and the other meshes on their classes"),
            HotRec && HotRec->PrivateStencil > 28 && Hot->CustomDepthStencilValue == HotRec->PrivateStencil
            && A->CustomDepthStencilValue == 8 && B->CustomDepthStencilValue == 9))
    {
        return false;
    }
    const int32 Private = HotRec->PrivateStencil;
    const FRsLabelTables& Tables = Rig.WS->GetLabelTables();
    int32 Wrong = 0;
    for (int32 s = 0; s < 256; ++s)
    {
        if (s != Private && (Tables.ClassOfStencil[s] != s || Tables.OwnerOfStencil[s] != FObjectKey()))
        {
            AddError(FString::Printf(TEXT("value %d, handed out by nobody, reads as class %d or has an owner"), s,
                Tables.ClassOfStencil[s]));
            ++Wrong;
        }
    }
    TestEqual(TEXT("values the world did not hand out that read as other than themselves"), Wrong, 0);
    TestEqual(TEXT("the private number reads as its mesh's class"), static_cast<int32>(Tables.ClassOfStencil[Private]), 7);
    TestTrue(TEXT("...owned by its mesh's actor"), Tables.OwnerOfStencil[Private] == FObjectKey(Hot->GetOwner()));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelTablesZeroTest,
    "RealisticSensors.Labels.Tables.ZeroIsUnlabelled", TestFlags)

bool FRSLabelTablesZeroTest::RunTest(const FString& Parameters)
{
    FTablesRig Rig;
    UStaticMeshComponent* Mesh = Rig.Spawn({ TEXT("RS_Seg=7") });
    if (!Rig.WS || !Mesh) { AddError(TEXT("rig setup failed")); return false; }
    TestEqual(TEXT("with no reader: 0 reads as class 0"), static_cast<int32>(Rig.WS->GetLabelTables().ClassOfStencil[0]), 0);
    Rig.StartWithInstances();
    TestEqual(TEXT("with instance numbers handed out: 0 reads as class 0"), static_cast<int32>(Rig.WS->GetLabelTables().ClassOfStencil[0]), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelTablesReleasedIsItselfTest,
    "RealisticSensors.Labels.Tables.ReleasedNumberIsItselfAgain", TestFlags)

bool FRSLabelTablesReleasedIsItselfTest::RunTest(const FString& Parameters)
{
    FTablesRig Rig;
    UStaticMeshComponent* Hot = Rig.Spawn({ TEXT("RS_Seg=7"), TEXT("RS_Thermal=45") });
    if (!Rig.WS || !Hot) { AddError(TEXT("rig setup failed")); return false; }
    Rig.StartLidar();   // a reader stays when thermal leaves
    UThermalSensor* Thermal = Rig.StartThermal();
    const int32 P = Hot->CustomDepthStencilValue;
    if (!TestTrue(FString::Printf(TEXT("precondition: a private number reading as class 7 (%d)"), P),
            P > 28 && Rig.WS->GetLabelTables().ClassOfStencil[P] == 7)) { return false; }
    FTablesRig::Shutdown(Thermal);
    TestEqual(TEXT("given back, the number reads as itself"), static_cast<int32>(Rig.WS->GetLabelTables().ClassOfStencil[P]), P);
    TestEqual(TEXT("...and the mesh rests on its class"), Hot->CustomDepthStencilValue, 7);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
