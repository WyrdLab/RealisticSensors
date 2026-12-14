// ThermalBranchModeTests.cpp — branch mode's walk and its test switch (UThermalSensor, EThermalSourceMode::Branch).
//
//   .LeavesOutUnswitched — the resolve walk (ResolveBranchRows) leaves out of the thermal picture every component
//     that draws a material with no switch, a mesh and a component of another kind alike, and keeps a component whose
//     material carries it: a surface without the switch would draw its own look, which decodes as a plausible
//     temperature. A see-through slot does not leave its mesh out, switch or not: a mesh with one opaque switched slot
//     and one slot on an unswitched see-through material (the case the scene tool leaves: it refuses see-through
//     materials) is kept, its see-through slot named in a Warning. That the capture then draws the opaque slot and
//     leaves the see-through one empty (it draws no translucency) is not covered here: a capture needs a GPU. Driven
//     without a render target: the walk is called directly, as the capture calls it. A component without the switch
//     that the capture would not draw anyway (here one made invisible) is kept out too but neither counted nor named.
//   .LeavesOutConstantPins — a material that carries the switch but whose switched pin still compiles its constant
//     (the "use constant" flag beside a wire, Thermal/ThermalBranchPins.h) is left out and named once, and is drawn
//     after ClearConstantOnSwitchedPins; that call clears the flag on wired switched pins only. Editor builds (the flag
//     is editor-only data).
//   .LaunchSwitch — rs.Thermal.Branch.ReplacesMaterialMode: at 1 a sensor that asks for material mode is set to branch
//     mode, and one that asks for stencil mode is left alone; at 0 nothing changes.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.BranchMode; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Thermal/ThermalBranchTable.h"
#include "Thermal/ThermalBranchSettings.h"
#include "Thermal/ThermalBranchPins.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A material that carries the switch, as far as the walk can tell: the column parameter the scene tool adds. */
    UMaterial* MakeSwitchedMaterial(const TCHAR* Name, EBlendMode Blend = BLEND_Opaque)
    {
        UMaterial* Mat = NewObject<UMaterial>(GetTransientPackage(), Name, RF_Transient);
        Mat->BlendMode = Blend;
        UMaterialExpressionScalarParameter* Column = NewObject<UMaterialExpressionScalarParameter>(Mat);
        Column->ParameterName = RS::Thermal::Branch::ColumnParameterName();
        Column->DefaultValue = 0.0f;
        Mat->GetExpressionCollection().AddExpression(Column);
        Mat->UpdateCachedExpressionData();
        return Mat;
    }

    /** A mesh of two slots, (Solid, Glass), with no render data: the walk reads its slots only. */
    UStaticMeshComponent* AddTwoSlotMesh(AActor* Owner, UMaterialInterface* Solid, UMaterialInterface* Glass)
    {
        UStaticMesh* TwoSlots = NewObject<UStaticMesh>(GetTransientPackage(), TEXT("RsBranchTestTwoSlots"), RF_Transient);
        TwoSlots->GetStaticMaterials().Add(FStaticMaterial(Solid, TEXT("Solid")));
        TwoSlots->GetStaticMaterials().Add(FStaticMaterial(Glass, TEXT("Glass")));
        UStaticMeshComponent* Mesh = NewObject<UStaticMeshComponent>(Owner);
        Mesh->SetStaticMesh(TwoSlots);
        Owner->AddInstanceComponent(Mesh);
        Mesh->RegisterComponent();
        return Mesh;
    }

    UStaticMeshComponent* AddCube(AActor* Owner, UMaterialInterface* Material)
    {
        UStaticMeshComponent* Mesh = NewObject<UStaticMeshComponent>(Owner);
        Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
        if (Material) { Mesh->SetMaterial(0, Material); }
        Owner->AddInstanceComponent(Mesh);
        Mesh->RegisterComponent();
        return Mesh;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchLeavesOutUnswitchedTest,
    "RealisticSensors.Thermal.BranchMode.LeavesOutUnswitched",
    TestFlags)
bool FRSThermalBranchLeavesOutUnswitchedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Branch;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestSwitched"));
    // A see-through material with no switch, as the scene tool leaves one (it refuses see-through materials).
    UMaterial* SeeThrough = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchTestSeeThrough"), RF_Transient);
    SeeThrough->BlendMode = BLEND_Translucent;
    float Column = -1.0f;
    if (!TestTrue(TEXT("precondition: the test material carries the column parameter"),
            Switched->GetScalarParameterValue(FHashedMaterialParameterInfo(RS::Thermal::Branch::ColumnParameterName()),
                                              Column)))
    {
        return false;
    }

    AActor* Plain = Fx.World->SpawnActor<AActor>();
    AActor* Edited = Fx.World->SpawnActor<AActor>();
    AActor* Text = Fx.World->SpawnActor<AActor>();
    AActor* Glass = Fx.World->SpawnActor<AActor>();
    AActor* Unseen = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* UnseenMesh = AddCube(Unseen, nullptr);   // no switch, but never drawn: invisible
    UnseenMesh->SetVisibility(false);
    UStaticMeshComponent* PlainMesh = AddCube(Plain, nullptr);       // the engine's own material: no switch
    UStaticMeshComponent* EditedMesh = AddCube(Edited, Switched);
    UStaticMeshComponent* GlassMesh = AddTwoSlotMesh(Glass, Switched, SeeThrough);   // a car and its glass
    UTextRenderComponent* Label = NewObject<UTextRenderComponent>(Text);   // not a mesh, its own text material
    Text->AddInstanceComponent(Label);
    Label->RegisterComponent();
    if (!TestNotNull(TEXT("precondition: the cube mesh loaded"), PlainMesh->GetStaticMesh().Get())) { return false; }
    // One planted row on the plain cube: a left-out component gives up any row it held.
    const int32 RowSlot = GetDefault<URsThermalBranchSettings>()->RowSlot;
    PlainMesh->SetCustomPrimitiveDataFloat(RowSlot, 7.0f);

    AddExpectedMessagePlain(TEXT("2 component(s) left out of the thermal picture"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("1 see-through slot(s) are not drawn"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("[1] (/Engine/Transient.RsBranchTestSeeThrough)"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    Sensor->ResolveBranchRows(*Fx.World);

    auto LeftOut = [Sensor](const UPrimitiveComponent* C)
    {
        return Sensor->BranchLeftOut.ContainsByPredicate([C](const TWeakObjectPtr<UPrimitiveComponent>& W)
        {
            return W.Get() == C;
        });
    };
    TestTrue(TEXT("a mesh whose material has no switch is left out"), LeftOut(PlainMesh));
    TestTrue(TEXT("a component that is not a mesh, drawing a material with no switch, is left out"), LeftOut(Label));
    TestFalse(TEXT("a mesh whose material carries the switch is drawn"), LeftOut(EditedMesh));
    TestTrue(TEXT("an invisible mesh with no switch is kept out of the capture too"), LeftOut(UnseenMesh));
    TestFalse(TEXT("a mesh with an opaque switched slot and an unswitched see-through slot is not left out"),
              LeftOut(GlassMesh));
    const TArray<float>& Data = PlainMesh->GetCustomPrimitiveData().Data;
    TestEqual(TEXT("a left-out mesh holds row 0"), Data.IsValidIndex(RowSlot) ? Data[RowSlot] : 0.0f, 0.0f);

    // The tables gone: rows reset, the list with them.
    Sensor->ResetBranchRows();
    TestEqual(TEXT("ResetBranchRows empties the list"), Sensor->BranchLeftOut.Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchLeavesOutConstantPinsTest,
    "RealisticSensors.Thermal.BranchMode.LeavesOutConstantPins",
    TestFlags)
bool FRSThermalBranchLeavesOutConstantPinsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Branch;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    // A switched material whose Emissive is wired (here to a constant node, standing in for the switch) and keeps the
    // flag, as a material saved in the material editor before the tool wired it does; its Specular is unwired and
    // keeps the flag too, which is harmless (the pin is a constant either way) and must be left alone.
    UMaterial* Stuck = MakeSwitchedMaterial(TEXT("RsBranchTestStuckPins"));
    UMaterialExpressionConstant* Wire = NewObject<UMaterialExpressionConstant>(Stuck);
    Stuck->GetExpressionCollection().AddExpression(Wire);
    UMaterialEditorOnlyData* Data = Stuck->GetEditorOnlyData();
    if (!TestNotNull(TEXT("precondition: the material has editor-only data"), Data)) { return false; }
    Data->EmissiveColor.Connect(0, Wire);
    Data->EmissiveColor.UseConstant = 1;
    Data->Specular.UseConstant = 1;
    TArray<EMaterialProperty> Found = RS::Thermal::Branch::SwitchedPinsDrawingTheirConstant(*Stuck);
    TestEqual(TEXT("the wired pin with the flag is found, the unwired one is not"), Found.Num(), 1);
    TestTrue(TEXT("it is Emissive"), Found.Num() == 1 && Found[0] == MP_EmissiveColor);

    AActor* Owner = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* Mesh = AddCube(Owner, Stuck);
    if (!TestNotNull(TEXT("precondition: the cube mesh loaded"), Mesh->GetStaticMesh().Get())) { return false; }
    auto LeftOut = [Sensor, Mesh]()
    {
        return Sensor->BranchLeftOut.ContainsByPredicate([Mesh](const TWeakObjectPtr<UPrimitiveComponent>& W)
        {
            return W.Get() == Mesh;
        });
    };
    AddExpectedMessagePlain(TEXT("but those pins keep their \"use constant\" flag"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("left out of the thermal picture"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    Sensor->ResolveBranchRows(*Fx.World);
    TestTrue(TEXT("a switched material whose wired pin compiles its constant is left out"), LeftOut());

    const TArray<EMaterialProperty> Cleared = RS::Thermal::Branch::ClearConstantOnSwitchedPins(*Stuck);
    TestTrue(TEXT("the clear reaches the wired pin only"), Cleared.Num() == 1 && Cleared[0] == MP_EmissiveColor);
    TestFalse(TEXT("the wired pin compiles its wire now"), Data->EmissiveColor.UseConstant != 0);
    TestTrue(TEXT("the unwired pin keeps its flag"), Data->Specular.UseConstant != 0);
    Sensor->ResolveBranchRows(*Fx.World);
    TestFalse(TEXT("after the clear it is drawn"), LeftOut());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchLaunchSwitchTest,
    "RealisticSensors.Thermal.BranchMode.LaunchSwitch",
    TestFlags)
bool FRSThermalBranchLaunchSwitchTest::RunTest(const FString& Parameters)
{
    IConsoleVariable* Switch = IConsoleManager::Get().FindConsoleVariable(TEXT("rs.Thermal.Branch.ReplacesMaterialMode"));
    if (!TestNotNull(TEXT("the switch exists"), Switch)) { return false; }
    const int32 Before = Switch->GetInt();
    UThermalSensor* Sensor = NewObject<UThermalSensor>(GetTransientPackage());

    Switch->Set(0, ECVF_SetByCode);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    TestFalse(TEXT("off: material mode is left alone"), Sensor->ApplyBranchLaunchSwitch());
    TestTrue(TEXT("off: still material mode"), Sensor->Config.SourceMode == EThermalSourceMode::Material);

    Switch->Set(1, ECVF_SetByCode);
    AddExpectedMessagePlain(TEXT("rs.Thermal.Branch.ReplacesMaterialMode=1 runs it in branch mode"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 2);
    TestTrue(TEXT("on: material mode is replaced"), Sensor->ApplyBranchLaunchSwitch());
    TestTrue(TEXT("on: now branch mode"), Sensor->Config.SourceMode == EThermalSourceMode::Branch);
    TestFalse(TEXT("on: branch mode stays, no second line"), Sensor->ApplyBranchLaunchSwitch());
    Sensor->Config.SourceMode = EThermalSourceMode::Material;   // set again later, as configure_sensor would
    TestTrue(TEXT("on: a mode set to material again is replaced again"), Sensor->ApplyBranchLaunchSwitch());
    Sensor->Config.SourceMode = EThermalSourceMode::Stencil;
    TestFalse(TEXT("on: stencil mode is left alone"), Sensor->ApplyBranchLaunchSwitch());
    TestTrue(TEXT("on: still stencil mode"), Sensor->Config.SourceMode == EThermalSourceMode::Stencil);

    Switch->Set(Before, ECVF_SetByCode);
    return true;
}

#endif
