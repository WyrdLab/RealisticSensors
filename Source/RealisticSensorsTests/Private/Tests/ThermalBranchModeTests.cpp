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
//     leaves, a mesh whose flag and stencil the labels set left as it was; a coloured-transmittance one, which cannot
//     be drawn solid, leaves its mesh out, named in a Warning; an additive one is light-like, not a surface: its mesh is
//     kept out without a Warning (.KeepsNonSurfacesOut). That the capture draws the switched one solid needs a GPU:
//     the stage runs show it.
//   .SeveralSensors — two branch-mode sensors of one world: neither is refused, both hand their view to the world's
//     rows, each builds its index picture from the same rows (the later resolve makes the earlier sensor build its
//     picture again), and leaving takes the rows away.
//   .PrivateCopyOnce — the private copy of a slot's material that carries an object's heat-pattern texture is made at
//     the first call and found on the slot at every later one: a new texture points the same copy at it. When the
//     world's last branch-mode sensor leaves, the slot gets its own material back.
//   .GameInstanceKept — a slot that already holds a dynamic instance of the game's own takes the heat-pattern texture on
//     that instance: no copy is made (the engine takes no dynamic instance as a parent, so a copy would have none and
//     draw the default material in every view), and the instance keeps its parent and its own parameter values.
//   .LeavesOutConstantPins — a material that carries the switch but whose switched pin still compiles its constant
//     (the "use constant" flag beside a wire, Thermal/ThermalBranchPins.h) is left out and named once, and is drawn
//     after ClearConstantOnSwitchedPins; that call clears the flag on wired switched pins only. Editor builds (the flag
//     is editor-only data).
//   .LaunchSwitch — rs.Thermal.Branch.ReplacesMaterialMode: at 1 a sensor that asks for material mode is set to branch
//     mode, and one that asks for stencil mode is left alone; at 0 nothing changes.
//   .KeepsNonSurfacesOut — a particle effect, a sprite, a mesh with a sky material and a mesh with an additive material
//     are kept off the capture's show-only list (BranchDrawn) whatever their materials carry, each on the left-out list
//     with its reason and none in the left-out Warning; a switched mesh is on the list. A mesh added after the resolve
//     is not on it (the capture draws nothing it was not given) until the next resolve; an effect attached after the
//     resolve is not on it then, nor after the next resolve.
//   .HideShowsWhatThePassDraws — UntaggedFallback Hide (material mode's version:
//     RealisticSensors.Thermal.TrueDepth.HideModeShowsWhatThePassDraws): the bound mesh is on the show-only list, the
//     untagged one is not (what is behind it shows) and is on the left-out list as hide mode's; at Ambient both are
//     drawn. With a renderer (not under -nullrhi, where the tables have no render resource) the capture is sent that
//     list as a show-only list.
//   .LeftOutListFile — WriteBranchLeftOutList writes every left-out component of every branch-mode sensor, with its
//     material and reason, as JSON; the count it returns is the entries written.
//   RealisticSensors.Thermal.NonSurface.MaterialModeHidesThem — material mode keeps the same things out of its pass: a
//     sky mesh and an additive one hidden for the pass and never swapped, a sprite hidden, no particles, no clouds.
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
#include "../TestTrueDepthThermalSensor.h"
#include "../TestNullRhiReadback.h"
#include "Thermal/ThermalNonSurface.h"
#include "Components/MaterialBillboardComponent.h"
#include "Particles/ParticleSystemComponent.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"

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

    /** Counts the Warning lines that contain Needle while it is registered with GLog. */
    struct FWarningCounter : public FOutputDevice
    {
        FString Needle;
        int32 Count = 0;
        explicit FWarningCounter(const FString& InNeedle) : Needle(InNeedle) { GLog->AddOutputDevice(this); }
        virtual ~FWarningCounter() override { GLog->RemoveOutputDevice(this); }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
        {
            if (Verbosity == ELogVerbosity::Warning && FCString::Strstr(V, *Needle)) { ++Count; }
        }
        int32 Num() const
        {
            GLog->Flush();
            return Count;
        }
    };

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
    UMaterial* Tinted = MakeSwitchedMaterial(TEXT("RsBranchTestSwitchedTinted"), BLEND_TranslucentColoredTransmittance);
    TestFalse(TEXT("precondition: the test glass's Opacity is not wired past a switch"),
              RS::Thermal::Branch::OpacityBypassesSwitch(*Glass));

    AActor* Car = Fx.World->SpawnActor<AActor>();
    AActor* Lamp = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* CarMesh = AddTwoSlotMesh(Car, Switched, Glass);
    UStaticMeshComponent* LampMesh = AddTwoSlotMesh(Lamp, Switched, Additive);
    UStaticMeshComponent* TintedMesh = AddTwoSlotMesh(Fx.World->SpawnActor<AActor>(), Switched, Tinted);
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
    TestTrue(TEXT("so does a coloured-transmittance one"), LeftOut(TintedMesh));
    // The nearest see-through surface: a drawn see-through mesh renders custom depth while a branch-mode sensor is in
    // the world; one without a see-through slot, and one left out, are untouched; one the labels set keeps its values.
    TestTrue(TEXT("a drawn see-through mesh renders custom depth"),
             CarMesh->bRenderCustomDepth && PaneMesh->bRenderCustomDepth);
    TestFalse(TEXT("an opaque-only mesh does not"), SolidMesh->bRenderCustomDepth);
    TestFalse(TEXT("nor a left-out one"), LampMesh->bRenderCustomDepth || TintedMesh->bRenderCustomDepth);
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
    // The world's last branch-mode sensor leaves: the slot's own material is back, the copy let go.
    Sensor->LeaveBranchWorld();
    TestTrue(TEXT("the last sensor out puts the slot's own material back"), Cube->GetMaterial(0) == Switched);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchKeepsNonSurfacesOutTest,
    "RealisticSensors.Thermal.BranchMode.KeepsNonSurfacesOut",
    TestFlags)
bool FRSThermalBranchKeepsNonSurfacesOutTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Branch;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    // Every one of them carries the switch: what keeps it out is what it is, not its material.
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestSurface"));
    UMaterial* Sky = MakeSwitchedMaterial(TEXT("RsBranchTestSky"));
    Sky->bIsSky = true;
    UMaterial* Additive = MakeSwitchedMaterial(TEXT("RsBranchTestSmoke"), BLEND_Additive);

    UStaticMeshComponent* Surface = AddCube(Fx.World->SpawnActor<AActor>(), Switched);
    UStaticMeshComponent* Dome = AddCube(Fx.World->SpawnActor<AActor>(), Sky);
    UStaticMeshComponent* Smoke = AddCube(Fx.World->SpawnActor<AActor>(), Additive);
    AActor* FxActor = Fx.World->SpawnActor<AActor>();
    UParticleSystemComponent* Sparks = NewObject<UParticleSystemComponent>(FxActor);
    FxActor->AddInstanceComponent(Sparks);
    Sparks->RegisterComponent();
    AActor* SpriteActor = Fx.World->SpawnActor<AActor>();
    UMaterialBillboardComponent* Sprite = NewObject<UMaterialBillboardComponent>(SpriteActor);
    Sprite->AddElement(Switched, nullptr, false, 1.0f, 1.0f, nullptr);
    SpriteActor->AddInstanceComponent(Sprite);
    Sprite->RegisterComponent();

    TestNull(TEXT("a switched cube is a surface"), RS::Thermal::NonSurfaceReason(*Surface));
    TestNotNull(TEXT("a particle effect is not"), RS::Thermal::NonSurfaceReason(*Sparks));
    TestNotNull(TEXT("nor a sprite"), RS::Thermal::NonSurfaceReason(*Sprite));
    TestNotNull(TEXT("nor a mesh with a sky material"), RS::Thermal::NonSurfaceReason(*Dome));
    TestNotNull(TEXT("nor one with an additive material"), RS::Thermal::NonSurfaceReason(*Smoke));

    FWarningCounter LeftOutWarnings(TEXT("left out of the thermal picture"));
    Sensor->ResolveBranchRows(*Fx.World);
    TestEqual(TEXT("none of them is named in the left-out Warning"), LeftOutWarnings.Num(), 0);
    auto Drawn = [Sensor](const UPrimitiveComponent* C)
    {
        return Sensor->BranchDrawn.ContainsByPredicate([C](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == C; });
    };
    auto Reason = [Sensor](const UPrimitiveComponent* C) -> FString
    {
        const FString Object = FString::Printf(TEXT("%s.%s"), *GetNameSafe(C->GetOwner()), *C->GetName());
        const auto* E = Sensor->BranchLeftOutList.FindByPredicate([&Object](const auto& X) { return X.Object == Object; });
        return E ? E->Reason : FString();
    };
    TestTrue(TEXT("the surface is drawn"), Drawn(Surface));
    for (const UPrimitiveComponent* C : { (const UPrimitiveComponent*)Dome, (const UPrimitiveComponent*)Smoke,
                                          (const UPrimitiveComponent*)Sparks, (const UPrimitiveComponent*)Sprite })
    {
        TestFalse(*FString::Printf(TEXT("%s is not drawn"), *C->GetName()), Drawn(C));
    }
    TestTrue(TEXT("the sky's reason"), Reason(Dome).Contains(TEXT("sky")));
    TestTrue(TEXT("the smoke's reason"), Reason(Smoke).Contains(TEXT("light-like")));
    TestTrue(TEXT("the effect's reason"), Reason(Sparks).Contains(TEXT("effect")));
    TestTrue(TEXT("the sprite's reason"), Reason(Sprite).Contains(TEXT("sprite")));

    // A switched mesh attached after the resolve: not drawn until the next one.
    UStaticMeshComponent* Late = AddCube(Fx.World->SpawnActor<AActor>(), Switched);
    TestFalse(TEXT("a mesh added after the resolve is not on the list"), Drawn(Late));
    // An effect attached to a drawn surface's actor after the resolve: not drawn now, nor after the next resolve.
    UParticleSystemComponent* LateSparks = NewObject<UParticleSystemComponent>(Surface->GetOwner());
    Surface->GetOwner()->AddInstanceComponent(LateSparks);
    LateSparks->RegisterComponent();
    TestFalse(TEXT("an effect attached after the resolve is not on the list"), Drawn(LateSparks));
    Sensor->ResolveBranchRows(*Fx.World);
    TestTrue(TEXT("the next resolve puts the late mesh on"), Drawn(Late));
    TestFalse(TEXT("and leaves the late effect off"), Drawn(LateSparks));
    TestTrue(TEXT("the late effect's reason"), Reason(LateSparks).Contains(TEXT("effect")));
    Sensor->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchHideTest,
    "RealisticSensors.Thermal.BranchMode.HideShowsWhatThePassDraws",
    TestFlags)
bool FRSThermalBranchHideTest::RunTest(const FString& Parameters)
{
    // Material mode's version: RealisticSensors.Thermal.TrueDepth.HideModeShowsWhatThePassDraws.
    RealisticSensorsTests::FControllerFixture Fx;
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestHide"));
    AActor* BoundActor = Fx.World->SpawnActor<AActor>();
    BoundActor->Tags.Add(FName(TEXT("RS_Thermal=45")));
    UStaticMeshComponent* Bound = AddCube(BoundActor, Switched);
    UStaticMeshComponent* Untagged = AddCube(Fx.World->SpawnActor<AActor>(), Switched);

    UTestTrueDepthThermalSensor* S = NewObject<UTestTrueDepthThermalSensor>(Fx.HostActor, TEXT("BranchHide"));
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    S->Config.SourceMode = EThermalSourceMode::Branch;
    S->Config.UntaggedFallback = EUntaggedFallback::Hide;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    static_cast<UCameraSensorBase*>(S)->InitializeSensor();
    if (!TestTrue(TEXT("precondition: the sensor started under this RHI"), S->IsInitialized())) { return false; }
    if (!TestTrue(TEXT("precondition: the tagged cube is bound"),
            S->ActorMIDBindings.ContainsByPredicate([BoundActor](const FThermalMaterialModeBinding& B)
            {
                return B.Actor.Get() == BoundActor && B.MID != nullptr;
            })))
    {
        return false;
    }

    auto Drawn = [S]()
    {
        TArray<const UPrimitiveComponent*> Out;
        for (const TWeakObjectPtr<UPrimitiveComponent>& W : S->BranchDrawn) { Out.Add(W.Get()); }
        return Out;
    };
    S->ResolveBranchRows(*Fx.World);
    const TArray<const UPrimitiveComponent*> BoundOnly = { Bound };
    TestTrue(TEXT("the list is the bound cube alone: the untagged one is not drawn, what is behind it shows"),
             Drawn() == BoundOnly);
    const FString UntaggedName = FString::Printf(TEXT("%s.%s"), *GetNameSafe(Untagged->GetOwner()), *Untagged->GetName());
    const auto* Entry = S->BranchLeftOutList.FindByPredicate([&UntaggedName](const auto& E) { return E.Object == UntaggedName; });
    TestTrue(TEXT("the untagged cube is on the left-out list as hide mode's"),
             Entry && Entry->Reason.Contains(TEXT("hide mode")));
    // With a renderer the capture is sent exactly that list, as a show-only list (under -nullrhi the tables have no
    // render resource and the branch capture draws nothing).
    if (FApp::CanEverRender())
    {
        const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(0, 1.0, INDEX_NONE);
        TestTrue(TEXT("capture 0 ran"), S->PerformCapture(Timing));
        if (TestTrue(TEXT("the thermal pass rendered"), S->Renders.Num() >= 1))
        {
            TestEqual(TEXT("the branch pass shows only its list"), (int32)S->Renders[0].RenderMode,
                      (int32)ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList);
            TestTrue(TEXT("and the list is the bound cube alone"), S->Renders[0].ShowOnly == BoundOnly);
        }
    }

    // Ambient: the untagged cube is drawn too, with the ambient values.
    S->Config.UntaggedFallback = EUntaggedFallback::Ambient;
    S->ResolveBranchRows(*Fx.World);
    const TArray<const UPrimitiveComponent*> Both = Drawn();
    FString Names;
    for (const UPrimitiveComponent* C : Both) { Names += FString::Printf(TEXT("%s.%s "), *GetNameSafe(C ? C->GetOwner() : nullptr), *GetNameSafe(C)); }
    TestTrue(*FString::Printf(TEXT("at Ambient both cubes are drawn (drawn: %s)"), *Names),
             Both.Num() == 2 && Both.Contains(Bound) && Both.Contains(Untagged));
    S->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchLeftOutListFileTest,
    "RealisticSensors.Thermal.BranchMode.LeftOutListFile",
    TestFlags)
bool FRSThermalBranchLeftOutListFileTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor, TEXT("BranchListed"));
    Sensor->Config.SourceMode = EThermalSourceMode::Branch;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    UStaticMeshComponent* Plain = AddCube(Fx.World->SpawnActor<AActor>(), nullptr);   // no switch
    UStaticMeshComponent* Smoke = AddCube(Fx.World->SpawnActor<AActor>(),
                                          MakeSwitchedMaterial(TEXT("RsBranchTestListedSmoke"), BLEND_Additive));
    AddExpectedMessagePlain(TEXT("1 component(s) left out of the thermal picture"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    Sensor->ResolveBranchRows(*Fx.World);

    const FString Path = FPaths::AutomationTransientDir() / TEXT("RsBranchLeftOut.json");
    const int32 Written = UThermalSensor::WriteBranchLeftOutList(Path);
    FString Text;
    if (!TestTrue(TEXT("the file is there"), FFileHelper::LoadFileToString(Text, *Path))) { return false; }
    TSharedPtr<FJsonObject> Root;
    if (!TestTrue(TEXT("it is JSON"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) && Root)) { return false; }
    const TArray<TSharedPtr<FJsonValue>>* Sensors = nullptr;
    TestTrue(TEXT("with a sensors list"), Root->TryGetArrayField(TEXT("sensors"), Sensors));
    const FString Me = FString::Printf(TEXT("%s.%s"), *GetNameSafe(Fx.HostActor), *Sensor->GetName());
    const TSharedPtr<FJsonObject>* Mine = nullptr;
    int32 Total = 0;
    for (const TSharedPtr<FJsonValue>& V : Sensors ? *Sensors : TArray<TSharedPtr<FJsonValue>>())
    {
        const TSharedPtr<FJsonObject>& O = V->AsObject();
        Total += O->GetArrayField(TEXT("left_out")).Num();
        if (O->GetStringField(TEXT("sensor")) == Me) { Mine = &V->AsObject(); }
    }
    TestEqual(TEXT("the count returned is the entries written"), Written, Total);
    if (!TestNotNull(TEXT("this sensor is in it"), Mine)) { return false; }
    TMap<FString, TPair<FString, FString>> ByObject;
    for (const TSharedPtr<FJsonValue>& V : (*Mine)->GetArrayField(TEXT("left_out")))
    {
        const TSharedPtr<FJsonObject>& E = V->AsObject();
        ByObject.Add(E->GetStringField(TEXT("object")), { E->GetStringField(TEXT("material")), E->GetStringField(TEXT("reason")) });
    }
    const auto* PlainEntry = ByObject.Find(FString::Printf(TEXT("%s.%s"), *GetNameSafe(Plain->GetOwner()), *Plain->GetName()));
    const auto* SmokeEntry = ByObject.Find(FString::Printf(TEXT("%s.%s"), *GetNameSafe(Smoke->GetOwner()), *Smoke->GetName()));
    TestTrue(TEXT("the unswitched cube, with its material and why"),
             PlainEntry && !PlainEntry->Key.IsEmpty() && PlainEntry->Value.Contains(TEXT("no thermal switch")));
    TestTrue(TEXT("the smoke, with why"), SmokeEntry && SmokeEntry->Value.Contains(TEXT("light-like")));
    IFileManager::Get().Delete(*Path);
    Sensor->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalNonSurfaceMaterialModeTest,
    "RealisticSensors.Thermal.NonSurface.MaterialModeHidesThem",
    TestFlags)
bool FRSThermalNonSurfaceMaterialModeTest::RunTest(const FString& Parameters)
{
    // Material mode keeps the same things out of its pass as branch mode (Thermal/ThermalNonSurface.h): a mesh with a
    // sky material and one with an additive material are hidden for the pass and never swapped, a sprite is hidden,
    // and the pass draws no particles and no clouds; an ordinary mesh is swapped and drawn.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    RealisticSensorsTests::FControllerFixture Fx;
    UMaterial* Sky = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsMatModeTestSky"), RF_Transient);
    Sky->bIsSky = true;
    UMaterial* Additive = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsMatModeTestSmoke"), RF_Transient);
    Additive->BlendMode = BLEND_Additive;
    UStaticMeshComponent* Surface = AddCube(Fx.World->SpawnActor<AActor>(), nullptr);
    UStaticMeshComponent* Dome = AddCube(Fx.World->SpawnActor<AActor>(), Sky);
    UStaticMeshComponent* Smoke = AddCube(Fx.World->SpawnActor<AActor>(), Additive);
    AActor* SpriteActor = Fx.World->SpawnActor<AActor>();
    UMaterialBillboardComponent* Sprite = NewObject<UMaterialBillboardComponent>(SpriteActor);
    SpriteActor->AddInstanceComponent(Sprite);
    Sprite->RegisterComponent();

    UTestTrueDepthThermalSensor* S = NewObject<UTestTrueDepthThermalSensor>(Fx.HostActor, TEXT("MatModeNonSurface"));
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    S->Config.SourceMode = EThermalSourceMode::Material;
    S->WatchedMeshes = { Surface, Dome, Smoke };
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    static_cast<UCameraSensorBase*>(S)->InitializeSensor();
    if (!TestTrue(TEXT("precondition: the sensor started under this RHI"), S->IsInitialized())) { return false; }
    const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(0, 1.0, INDEX_NONE);
    TestTrue(TEXT("capture 0 ran"), S->PerformCapture(Timing));
    // The thermal pass is the render whose watched surface carries the pass material (the distance picture before it
    // draws the scene's own).
    const FTrueDepthRenderSeen* Pass = S->Renders.FindByPredicate([Surface](const FTrueDepthRenderSeen& R)
    {
        return R.WatchedMaterials.Num() == 3 && R.WatchedMaterials[0] != Surface->GetMaterial(0);
    });
    if (!TestNotNull(TEXT("the thermal pass rendered with the surface swapped"), Pass)) { return false; }
    TestTrue(TEXT("the sky mesh is hidden for the pass"), Pass->Hidden.Contains(Dome));
    TestTrue(TEXT("so is the additive one"), Pass->Hidden.Contains(Smoke));
    TestTrue(TEXT("and the sprite"), Pass->Hidden.Contains(Sprite));
    TestFalse(TEXT("the surface is not"), Pass->Hidden.Contains(Surface));
    TestTrue(TEXT("the sky mesh keeps its own material (never swapped)"), Pass->WatchedMaterials[1] == Sky);
    TestTrue(TEXT("so does the additive one"), Pass->WatchedMaterials[2] == Additive);
    TestFalse(TEXT("no particles in the pass"), Pass->bParticles);
    TestFalse(TEXT("no clouds"), Pass->bCloud);
    TestFalse(TEXT("the capture's own hidden list is back after the capture"),
              S->HiddenComponents.ContainsByPredicate([Dome](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == Dome; }));
    return true;
}

#endif
