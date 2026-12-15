// ThermalBranchModeTests.cpp — branch mode's walk and its test switch (UThermalSensor, EThermalSourceMode::Branch).
//
//   .LeavesOutUnswitched — the resolve walk (ResolveBranchRows) leaves out of the thermal picture every component
//     that draws a material with no switch, a mesh and a component of another kind alike, and keeps a component whose
//     material carries it: a surface without the switch would draw its own look, which decodes as a plausible
//     temperature. A see-through slot is a slot like any other: on a material with no switch it leaves its mesh out
//     too. Driven without a render target: the walk is called directly, as the capture calls it, and then the world's
//     rows (UpdateBranchWorldRows), which take a planted row off a left-out mesh. A component without the switch
//     that the capture would not draw anyway (here one made invisible) is kept out too but neither counted nor named.
//   .SeeThroughSolid — a see-through slot whose material carries the switch is drawn (solid: the switch gives it
//     Opacity 1 in the thermal view) and its mesh kept, named in a Log line, a premultiplied (alpha composite) one as a
//     translucent one (the scene tool edits both), and while a branch-mode sensor is in the world it renders custom
//     depth (the thermal side keeps the nearest see-through surface by it), switched off again when the last one
//     leaves, a mesh whose flag and stencil the labels set left as it was; an additive one, which cannot be drawn
//     solid, leaves its mesh out, named in a Warning. That the capture draws the switched one solid needs a GPU: the
//     stage runs show it.
//   .SeveralSensors — two branch-mode sensors of one world: neither is refused, both hand their view to the world's
//     rows, each builds its index picture from the same rows (the later resolve makes the earlier sensor build its
//     picture again), and leaving takes the rows away.
//   .PrivateCopyOnce — the private copy of a slot's material that carries an object's heat-pattern texture is made at
//     the first call and found on the slot at every later one: a new texture points the same copy at it.
//   .GameInstanceKept — a slot that already holds a dynamic instance of the game's own takes the heat-pattern texture on
//     that instance: no copy is made (the engine takes no dynamic instance as a parent, so a copy would have none and
//     draw the default material in every view), and the instance keeps its parent and its own parameter values.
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
#include "Materials/MaterialInstanceDynamic.h"
#include "Engine/Texture.h"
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
        UStaticMesh* TwoSlots = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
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
    // A see-through material with no switch.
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

    AddExpectedMessagePlain(TEXT("3 component(s) left out of the thermal picture"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    Sensor->ResolveBranchRows(*Fx.World);
    Sensor->UpdateBranchWorldRows(*Fx.World);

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
    TestTrue(TEXT("a mesh with an opaque switched slot and an unswitched see-through slot is left out"),
             LeftOut(GlassMesh));
    const TArray<float>& Data = PlainMesh->GetCustomPrimitiveData().Data;
    TestEqual(TEXT("a left-out mesh holds row 0"), Data.IsValidIndex(RowSlot) ? Data[RowSlot] : 0.0f, 0.0f);

    // The tables gone: rows reset, the list with them.
    Sensor->LeaveBranchWorld();
    Sensor->ResetBranchRows();
    TestEqual(TEXT("ResetBranchRows empties the list"), Sensor->BranchLeftOut.Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchSeeThroughSolidTest,
    "RealisticSensors.Thermal.BranchMode.SeeThroughSolid",
    TestFlags)
bool FRSThermalBranchSeeThroughSolidTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Branch;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestSolid"));
    UMaterial* Glass = MakeSwitchedMaterial(TEXT("RsBranchTestSwitchedGlass"), BLEND_Translucent);
    UMaterial* Composite = MakeSwitchedMaterial(TEXT("RsBranchTestSwitchedComposite"), BLEND_AlphaComposite);
    UMaterial* Additive = MakeSwitchedMaterial(TEXT("RsBranchTestSwitchedAdditive"), BLEND_Additive);
    TestFalse(TEXT("precondition: the test glass's Opacity is not wired past a switch"),
              RS::Thermal::Branch::OpacityBypassesSwitch(*Glass));

    AActor* Car = Fx.World->SpawnActor<AActor>();
    AActor* Lamp = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* CarMesh = AddTwoSlotMesh(Car, Switched, Glass);
    UStaticMeshComponent* LampMesh = AddTwoSlotMesh(Lamp, Switched, Additive);
    UStaticMeshComponent* PaneMesh = AddTwoSlotMesh(Fx.World->SpawnActor<AActor>(), Switched, Composite);
    UStaticMeshComponent* SolidMesh = AddCube(Fx.World->SpawnActor<AActor>(), Switched);
    // A mesh whose custom depth and stencil the labels set (RS ADR-0051) before the sensor came.
    UStaticMeshComponent* LabelledMesh = AddTwoSlotMesh(Fx.World->SpawnActor<AActor>(), Switched, Glass);
    LabelledMesh->SetRenderCustomDepth(true);
    LabelledMesh->SetCustomDepthStencilValue(5);

    AddExpectedMessagePlain(TEXT("cannot be drawn solid"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("1 component(s) left out of the thermal picture"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    Sensor->ResolveBranchRows(*Fx.World);
    auto LeftOut = [Sensor](const UPrimitiveComponent* C)
    {
        return Sensor->BranchLeftOut.ContainsByPredicate([C](const TWeakObjectPtr<UPrimitiveComponent>& W)
        {
            return W.Get() == C;
        });
    };
    TestFalse(TEXT("a switched see-through slot keeps its mesh in the picture"), LeftOut(CarMesh));
    TestFalse(TEXT("so does a switched premultiplied (alpha composite) one"), LeftOut(PaneMesh));
    TestTrue(TEXT("an additive slot leaves its mesh out"), LeftOut(LampMesh));
    // The nearest see-through surface: a drawn see-through mesh renders custom depth while a branch-mode sensor is in
    // the world; one without a see-through slot, and one left out, are untouched; one the labels set keeps its values.
    TestTrue(TEXT("a drawn see-through mesh renders custom depth"),
             CarMesh->bRenderCustomDepth && PaneMesh->bRenderCustomDepth);
    TestFalse(TEXT("an opaque-only mesh does not"), SolidMesh->bRenderCustomDepth);
    TestFalse(TEXT("nor a left-out one"), LampMesh->bRenderCustomDepth);
    TestTrue(TEXT("a labelled mesh keeps its custom depth"), LabelledMesh->bRenderCustomDepth);
    TestEqual(TEXT("and its stencil"), LabelledMesh->CustomDepthStencilValue, 5);
    Sensor->LeaveBranchWorld();
    TestFalse(TEXT("the last branch-mode sensor out switches it off again"),
              CarMesh->bRenderCustomDepth || PaneMesh->bRenderCustomDepth);
    TestTrue(TEXT("but not on the labelled mesh"), LabelledMesh->bRenderCustomDepth);
    TestEqual(TEXT("whose stencil is unchanged"), LabelledMesh->CustomDepthStencilValue, 5);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchSeveralSensorsTest,
    "RealisticSensors.Thermal.BranchMode.SeveralSensors",
    TestFlags)
bool FRSThermalBranchSeveralSensorsTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal::Branch;
    RealisticSensorsTests::FControllerFixture Fx;
    auto AddSensor = [&Fx]()
    {
        UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
        Sensor->Config.SourceMode = EThermalSourceMode::Branch;
        Fx.HostActor->AddInstanceComponent(Sensor);
        Sensor->RegisterComponent();
        return Sensor;
    };
    UThermalSensor* First = AddSensor();
    UThermalSensor* Second = AddSensor();
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestShared"));
    UStaticMeshComponent* Cube = AddCube(Fx.World->SpawnActor<AActor>(), Switched);
    if (!TestNotNull(TEXT("precondition: the cube mesh loaded"), Cube->GetStaticMesh().Get())) { return false; }
    // A number planted on a cube neither sensor gives a key (its kind's values): the world's rows put it back to 0.
    const int32 RowSlot = GetDefault<URsThermalBranchSettings>()->RowSlot;
    Cube->SetCustomPrimitiveDataFloat(RowSlot, 9.0f);

    First->ResolveBranchRows(*Fx.World);
    First->UpdateBranchWorldRows(*Fx.World);
    const TArray<float>& Data = Cube->GetCustomPrimitiveData().Data;
    TestEqual(TEXT("the planted number is put right"), Data.IsValidIndex(RowSlot) ? Data[RowSlot] : -1.0f, 0.0f);
    TestEqual(TEXT("the first sensor's picture is whole"), First->BranchIndexTexels.Num(), IndexColumns * TableRows);
    const uint32 FirstGen = First->BranchIndexGeneration.Get(0);

    // The second sensor of the world: no refusal (an Error would fail this test), its view joins the rows.
    Second->ResolveBranchRows(*Fx.World);
    Second->UpdateBranchWorldRows(*Fx.World);
    TestEqual(TEXT("the second sensor's picture is whole"), Second->BranchIndexTexels.Num(), IndexColumns * TableRows);
    TestTrue(TEXT("the second view moved the rows"), Second->BranchIndexGeneration.Get(0) != FirstGen);
    First->UpdateBranchWorldRows(*Fx.World);
    TestEqual(TEXT("the first sensor builds its picture from the same rows"), First->BranchIndexGeneration.Get(0),
              Second->BranchIndexGeneration.Get(0));
    TestTrue(TEXT("and will write it before its next capture"), First->bBranchIndexUnwritten);

    // The second leaves: the first sees the rows move again.
    Second->LeaveBranchWorld();
    const uint32 Before = First->BranchIndexGeneration.Get(0);
    First->UpdateBranchWorldRows(*Fx.World);
    TestTrue(TEXT("a sensor leaving moves the rows"), First->BranchIndexGeneration.Get(0) != Before);
    First->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchPrivateCopyOnceTest,
    "RealisticSensors.Thermal.BranchMode.PrivateCopyOnce",
    TestFlags)
bool FRSThermalBranchPrivateCopyOnceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Branch;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestPatterned"));
    UStaticMeshComponent* Cube = AddCube(Fx.World->SpawnActor<AActor>(), Switched);
    UTexture* First = LoadObject<UTexture>(nullptr, TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture"));
    UTexture* Second = LoadObject<UTexture>(nullptr, TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture"));
    if (!TestNotNull(TEXT("precondition: textures"), First) || !TestNotNull(TEXT("precondition: textures"), Second))
    {
        return false;
    }

    UMaterialInstanceDynamic* Copy = Sensor->EnsureBranchPrivateCopy(*Cube, 0, *First);
    if (!TestNotNull(TEXT("a copy is made"), Copy)) { return false; }
    TestTrue(TEXT("the copy is on the slot"), Cube->GetMaterial(0) == Copy);
    TestTrue(TEXT("the copy is of the slot's own material"), Copy->Parent == Switched);
    TestTrue(TEXT("the copy is transient"), Copy->HasAnyFlags(RF_Transient));
    TestTrue(TEXT("the second call finds it"), Sensor->EnsureBranchPrivateCopy(*Cube, 0, *First) == Copy);
    TestTrue(TEXT("a new texture keeps the copy"), Sensor->EnsureBranchPrivateCopy(*Cube, 0, *Second) == Copy);
    UTexture* Has = nullptr;
    Copy->GetTextureParameterValue(FHashedMaterialParameterInfo(FName(TEXT("ThermalDataTex"))), Has);
    TestTrue(TEXT("and points it at the new texture"), Has == Second);
    TestTrue(TEXT("still one copy on the slot"), Cube->GetMaterial(0) == Copy);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchGameInstanceKeptTest,
    "RealisticSensors.Thermal.BranchMode.GameInstanceKept",
    TestFlags)
bool FRSThermalBranchGameInstanceKeptTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Branch;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    // The game's own dynamic instance of a switched material, with a parameter of its own set.
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestGameOwned"));
    UMaterialExpressionScalarParameter* Tint = NewObject<UMaterialExpressionScalarParameter>(Switched);
    Tint->ParameterName = TEXT("RsGameTint");
    Tint->DefaultValue = 0.0f;
    Switched->GetExpressionCollection().AddExpression(Tint);
    Switched->UpdateCachedExpressionData();
    UStaticMeshComponent* Cube = AddCube(Fx.World->SpawnActor<AActor>(), Switched);
    UMaterialInstanceDynamic* Game = UMaterialInstanceDynamic::Create(Switched, Cube);
    if (!TestNotNull(TEXT("precondition: the game's instance"), Game)) { return false; }
    Game->SetScalarParameterValue(TEXT("RsGameTint"), 0.25f);
    Cube->SetMaterial(0, Game);
    UTexture* Pattern = LoadObject<UTexture>(nullptr, TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture"));
    if (!TestNotNull(TEXT("precondition: texture"), Pattern)) { return false; }

    UMaterialInstanceDynamic* Got = Sensor->EnsureBranchPrivateCopy(*Cube, 0, *Pattern);
    UMaterialInterface* const OnSlot = Cube->GetMaterial(0);
    TestTrue(TEXT("the game's instance is still on the slot"), OnSlot == Game);
    TestTrue(TEXT("and it is the one that carries the texture"), Got == Game);
    const UMaterialInstanceDynamic* Slot = Cast<UMaterialInstanceDynamic>(OnSlot);
    if (!TestNotNull(TEXT("the slot holds a dynamic instance"), Slot)) { return false; }
    TestTrue(TEXT("whose parent is valid (the switched material)"), Slot->Parent == Switched);
    float Value = -1.0f;
    TestTrue(TEXT("it keeps the game's parameter"),
             Slot->GetScalarParameterValue(FHashedMaterialParameterInfo(FName(TEXT("RsGameTint"))), Value));
    TestEqual(TEXT("at the game's value"), Value, 0.25f);
    UTexture* Has = nullptr;
    Slot->GetTextureParameterValue(FHashedMaterialParameterInfo(FName(TEXT("ThermalDataTex"))), Has);
    TestTrue(TEXT("and has the heat-pattern texture"), Has == Pattern);
    TestTrue(TEXT("a second call keeps it"), Sensor->EnsureBranchPrivateCopy(*Cube, 0, *Pattern) == Game);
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
