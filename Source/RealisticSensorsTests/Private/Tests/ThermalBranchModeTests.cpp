// ThermalBranchModeTests.cpp — material mode's walk (UThermalSensor, EThermalSourceMode::Material; RS ADR-0057).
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
//     translucent one (the scene tool edits both), and while a material-mode sensor is in the world it renders custom
//     depth (the thermal side keeps the nearest see-through surface by it), switched off again when the last one
//     leaves, a mesh whose flag and stencil the labels set left as it was; thin glass (coloured transmittance, which
//     a thin translucent shading model gets under Substrate) is drawn solid once its transmittance colour and coverage
//     pass the switch (WireThinTranslucentThroughSwitch: black and 1 in the thermal view), and leaves its mesh out,
//     named for its transmittance in a Warning, when they do not; a switched additive one among surface slots keeps its
//     mesh in, drawing nothing through its switch (.MixedComponent). That the capture draws the switched one solid needs a GPU:
//     the stage runs show it.
//   .SeveralSensors — two material-mode sensors of one world: neither is refused, both hand their view to the world's
//     rows, each builds its index picture from the same rows (the later resolve makes the earlier sensor build its
//     picture again), and leaving takes the rows away.
//   .PrivateCopyOnce — the private copy of a slot's material that carries an object's heat-pattern texture is made at
//     the first call and found on the slot at every later one: a new texture points the same copy at it. When the
//     world's last material-mode sensor leaves, the slot gets its own material back.
//   .GameInstanceKept — a slot that already holds a dynamic instance of the game's own takes the heat-pattern texture on
//     that instance: no copy is made (the engine takes no dynamic instance as a parent, so a copy would have none and
//     draw the default material in every view), and the instance keeps its parent and its own parameter values.
//   .LeavesOutConstantPins — a material that carries the switch but whose switched pin still compiles its constant
//     (the "use constant" flag beside a wire, Thermal/ThermalBranchPins.h) is left out and named once, and is drawn
//     after ClearConstantOnSwitchedPins; that call clears the flag on wired switched pins only. Editor builds (the flag
//     is editor-only data).
//   .KeepsNonSurfacesOut — a particle effect, a sprite, a mesh with a sky material and a mesh with an additive material
//     are kept off the drawn list (BranchDrawn, so on the capture's hidden list) whatever their materials carry, each on the left-out list
//     with its reason and none in the left-out Warning; a switched mesh is on the list. The next resolve puts a mesh
//     added after the resolve on it, and leaves an effect attached after it off.
//   .MixedComponent — a mesh with one switched light-like slot among surface slots is drawn and on no left-out list;
//     one whose light-like slot has no switch, or with an alpha-holdout or a sky slot among surface slots, is left out,
//     the slot named, in the left-out Warning; a mesh all light-like is not a surface. A light-like object on a
//     labelled actor is told in a Warning, one marked not a surface (RS_ThermalNotSurface) is not, and is kept out with
//     that reason. The engine's stock sky material (an instance too) is the sky, and every component of the stock sky
//     sphere is not a surface.
//   .LateContent — a spawned actor's rescan, a level added to or removed from the sensor's world make the next capture
//     resolve; another world's levels do not.
//   .LandscapeDirectRead — DirectCollectionRead names a material's direct read of MPC_ThermalScene, in its graph or a
//     function it calls, and none through MF_ThermalScene; the plugin's landscape and sun functions read none directly.
//   .HideShowsWhatThePassDraws — UntaggedFallback Hide: the bound mesh is on the show-only list, the
//     untagged one is not (what is behind it shows) and is on the left-out list as hide mode's; at Ambient both are
//     drawn. With a renderer (not under -nullrhi, where the tables have no render resource) the capture is sent that
//     list as a show-only list.
//   .AttributesFromAnyNode — a material whose attributes come from a function call or a blend: the scene tool's
//     WireSwitchAroundAttributes puts the switch between them and the pin (Break, Set); before, no switched pin is fed
//     by the switch, after every one is, the source's other attributes pass on, a see-through Opacity no longer
//     bypasses the switch.
//   .SceneChanges — each capture's check of the world (NoteBranchSceneChanges): a mesh attached to an actor already in
//     the world, a material or a mesh replaced on a live component, a component taken away each make the next capture
//     resolve; the attached mesh is then drawn, and a component given a material with no switch left out. So does a
//     component hidden or shown. A setting of the sensor or of its library changed makes every row resolve again. A
//     world that did not change makes no resolve.
//   .SceneHashCost — the check's cost on 10,000 mesh components (told, not judged); the hash is stable and moves with
//     one material. On 50,000 Nanite mesh components of six slots it costs 10 ms or less (judged).
//   .ChangeCost — a picture's branch stages at 10,000 and 50,000 mesh components, the world still and with one component
//     or one level coming or going before every picture, beside a walk of every actor (told, not judged).
//   .ChangedActorsOnly — after each kind of change (an actor spawned, found by the check or told by a rescan; a mesh
//     attached; a material or a mesh replaced; a component hidden and shown; an actor removed; a component destroyed;
//     several of them between two pictures; a level streamed in or out; a label given, changed or taken away; 70 actors at
//     once; each with two sensors in the world) the capture walks the changed actors alone, after a move none, after a
//     setting changed every actor; and what that leaves equals what a walk of every actor leaves: the capture's lists,
//     each component's key and row, the index picture, the lines, the member counts and the world's hash.
//   .LeftOutList — the RPC get_thermal_left_out answers every left-out component of the world's material-mode sensor,
//     with its material and reason; a sensor in material mode is not listed; "resolved" is asked when the list is (a
//     material replaced since the resolve says false before any capture).
//   .LeavesOutUnfedPins — a material with the column parameter whose switched pins are not fed by the switch's outputs
//     of their names (no switch call; two outputs swapped) is left out and named once; one wired as the tool wires it
//     is drawn. Editor builds (the graph is editor-only data).
//   .DrawnSlotsOnly — only the slots some section of a built mesh draws are judged: a slot no section draws, with no
//     switch or no material, leaves the mesh in; a drawn slot without a switch or without a material leaves it out; a
//     mesh with no render data has every slot judged. The library's DrawnSlots (the scene tool's) says the same.
//   .RespawnedUnderItsName — actors removed and spawned again under the same RS_Name have their levels and count in the
//       render set, for each sensor.
//   .MemberFollowsMove — a member level's probe follows its actor in material mode (FollowBranchMembers): moved 5 m it is
//     registered again where the actor is, moved 0.5 m it stays; 200 members moving 2 m per picture among 2,000 actors,
//     the time per picture told.
//   .LeftOutWarnedOnce — five left-out objects arriving one after another give one left-out Warning, and every one of
//     them is on the left-out list.
//   .TerrainSharedSet — a terrain drawn with a shared value set takes a line of its own (one for every terrain on that
//     set): it reads the set's values but for PatternMean, which is the shape factor the set's level is solved with
//     (the sun's height, a flat sheet's); the set's own line, which a mesh on the set draws, holds the same number
//     once the capture's push has run, and both follow the sun.
//   .TerrainProxyTag — a streaming proxy of a partitioned terrain with no value set of its own takes its main landscape
//     actor's; one with its own keeps it.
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
#include "Thermal/MaterialThermalLibrary.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionBlendMaterialAttributes.h"
#include "Materials/MaterialExpressionBreakMaterialAttributes.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionSetMaterialAttributes.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialParameterCollection.h"
#include "Control/SensorWorldSubsystem.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Engine/Texture.h"
#include "UObject/Package.h"
#include "../TestRenderNotingThermalSensor.h"
#include "../TestSwitchedMaterial.h"
#include "../TestNullRhiReadback.h"
#include "Thermal/ThermalNonSurface.h"
#include "Components/MaterialBillboardComponent.h"
#include "NiagaraComponent.h"
#include "Api/SensorApiSubsystem.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Materials/MaterialExpressionThinTranslucentMaterialOutput.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionLinearInterpolate.h"
#include "StaticMeshDescription.h"
#include "Engine/StaticMeshActor.h"
#include "EngineUtils.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/ThermalLevelRegistry.h"
#include "Thermal/ThermalLevelKeys.h"
#include "Control/ThermalObjectComponent.h"
#include "Thermal/ThermalEquilibrium.h"
#include "Landscape.h"
#include "LandscapeStreamingProxy.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::MakeSwitchedMaterial;
    using RealisticSensorsTests::OutputIndexNamed;

    /** The switch call of a material MakeSwitchedMaterial made, or null. */
    UMaterialExpressionMaterialFunctionCall* SwitchCallOf(UMaterial& Mat)
    {
        for (UMaterialExpression* E : Mat.GetExpressions())
        {
            if (RS::Thermal::Branch::IsSwitchCall(E)) { return Cast<UMaterialExpressionMaterialFunctionCall>(E); }
        }
        return nullptr;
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

    /** A static mesh built here: one small cube per drawn slot, each its own section, then Slots - Drawn slots no
     *  section draws. bNanite: a full build with Nanite on (its render data carries Nanite data); else a fast build. */
    UStaticMesh* MakeBuiltMesh(const int32 Drawn, const int32 Slots, const bool bNanite)
    {
        UStaticMesh* Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
        UStaticMeshDescription* Desc = UStaticMesh::CreateStaticMeshDescription(Mesh);
        for (int32 Slot = 0; Slot < Slots; ++Slot)
        {
            const FName Name(*FString::Printf(TEXT("Slot%d"), Slot));
            Mesh->GetStaticMaterials().Add(FStaticMaterial(nullptr, Name, Name));
            if (Slot >= Drawn) { continue; }
            const FPolygonGroupID Group = Desc->CreatePolygonGroup();
            Desc->SetPolygonGroupMaterialSlotName(Group, Name);
            FPolygonID PX, MX, PY, MY, PZ, MZ;
            Desc->CreateCube(FVector(30.0 * Slot, 0.0, 0.0), FVector(10.0), Group, PX, MX, PY, MY, PZ, MZ);
        }
        if (bNanite) { Mesh->GetNaniteSettings().bEnabled = true; }
        Mesh->BuildFromStaticMeshDescriptions({ Desc }, /*bBuildSimpleCollision*/ false, /*bFastBuild*/ !bNanite);
        return Mesh;
    }

    /** Add an MF_ThermalSide call to a test material (the scene tool's edit puts one in), and a Thin Translucent
     *  Material Output whose TransmittanceColor is wired to a green constant: thin glass, as a game's car glass. */
    void MakeThinGlass(UMaterial& Mat)
    {
        UMaterialExpressionMaterialFunctionCall* Side = NewObject<UMaterialExpressionMaterialFunctionCall>(&Mat);
        Mat.GetExpressionCollection().AddExpression(Side);
        Side->SetMaterialFunction(LoadObject<UMaterialFunction>(nullptr,
            TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_ThermalSide.MF_ThermalSide")));
        UMaterialExpressionThinTranslucentMaterialOutput* Thin = NewObject<UMaterialExpressionThinTranslucentMaterialOutput>(&Mat);
        Mat.GetExpressionCollection().AddExpression(Thin);
        UMaterialExpressionConstant3Vector* Tint = NewObject<UMaterialExpressionConstant3Vector>(&Mat);
        Tint->Constant = FLinearColor(0.2f, 0.8f, 0.3f);
        Mat.GetExpressionCollection().AddExpression(Tint);
        Thin->TransmittanceColor.Connect(0, Tint);
        Mat.UpdateCachedExpressionData();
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
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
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
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestSolid"));
    UMaterial* Glass = MakeSwitchedMaterial(TEXT("RsBranchTestSwitchedGlass"), BLEND_Translucent);
    UMaterial* Composite = MakeSwitchedMaterial(TEXT("RsBranchTestSwitchedComposite"), BLEND_AlphaComposite);
    UMaterial* Additive = MakeSwitchedMaterial(TEXT("RsBranchTestSwitchedAdditive"), BLEND_Additive);
    UMaterial* Tinted = MakeSwitchedMaterial(TEXT("RsBranchTestSwitchedTinted"), BLEND_TranslucentColoredTransmittance);
    MakeThinGlass(*Tinted);
    // Thin glass as a game makes it: a thin translucent shading model on a translucent material, which the engine
    // draws with coloured transmittance under Substrate. Routed by the scene tool's call.
    UMaterial* Thin = MakeSwitchedMaterial(TEXT("RsBranchTestSwitchedThin"), BLEND_Translucent);
    Thin->SetShadingModel(MSM_ThinTranslucent);
    MakeThinGlass(*Thin);
    TestFalse(TEXT("precondition: the test glass's Opacity is not wired past a switch"),
              RS::Thermal::Branch::OpacityBypassesSwitch(*Glass));
    TestTrue(TEXT("thin glass not routed lets the thermal view see through it"),
             RS::Thermal::Branch::ThinTranslucentBypassesSwitch(*Tinted));
    TestEqual(TEXT("the scene tool's call routes thin glass's transmittance through the switch"),
              URsThermalBranchPinLibrary::WireThinTranslucentThroughSwitch(Thin, TEXT("test")), FString());
    TestFalse(TEXT("... and then the thermal view cannot see through it"),
              RS::Thermal::Branch::ThinTranslucentBypassesSwitch(*Thin));
    TestEqual(TEXT("... and a second call adds nothing"), URsThermalBranchPinLibrary::WireThinTranslucentThroughSwitch(Thin, TEXT("test")),
              FString());
    int32 Lerps = 0;
    for (UMaterialExpression* E : Thin->GetExpressions()) { Lerps += E && E->IsA<UMaterialExpressionLinearInterpolate>() ? 1 : 0; }
    TestEqual(TEXT("... two Lerps in all"), Lerps, 2);
    AddInfo(FString::Printf(TEXT("thin translucent material's blend mode as the walk reads it: %s"),
                            *StaticEnum<EBlendMode>()->GetNameStringByValue(Thin->GetBlendMode())));

    AActor* Car = Fx.World->SpawnActor<AActor>();
    AActor* Lamp = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* CarMesh = AddTwoSlotMesh(Car, Switched, Glass);
    UStaticMeshComponent* LampMesh = AddTwoSlotMesh(Lamp, Switched, Additive);
    UStaticMeshComponent* TintedMesh = AddTwoSlotMesh(Fx.World->SpawnActor<AActor>(), Switched, Tinted);
    UStaticMeshComponent* ThinMesh = AddTwoSlotMesh(Fx.World->SpawnActor<AActor>(), Switched, Thin);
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
    TestFalse(TEXT("a switched additive slot keeps its mesh in: it draws nothing through its switch (.MixedComponent)"),
              LeftOut(LampMesh));
    TestTrue(TEXT("a coloured-transmittance (thin glass) one whose transmittance does not pass the switch is left out"),
             LeftOut(TintedMesh));
    const auto* TintedEntry = Sensor->BranchLeftOutList.FindByPredicate([TintedMesh](const UThermalSensor::FBranchLeftOutEntry& E)
    {
        return E.Object == FString::Printf(TEXT("%s.%s"), *GetNameSafe(TintedMesh->GetOwner()), *TintedMesh->GetName());
    });
    TestTrue(TEXT("... named for its transmittance"), TintedEntry && TintedEntry->Reason.Contains(TEXT("transmittance")));
    TestFalse(TEXT("thin glass whose transmittance passes the switch is drawn, solid"), LeftOut(ThinMesh));
    TestTrue(TEXT("... and renders custom depth (the nearest see-through surface)"), ThinMesh->bRenderCustomDepth);
    // The nearest see-through surface: a drawn see-through mesh renders custom depth while a material-mode sensor is in
    // the world; one without a see-through slot (a light-like slot is none), and one left out, are untouched; one the
    // labels set keeps its values.
    TestTrue(TEXT("a drawn see-through mesh renders custom depth"),
             CarMesh->bRenderCustomDepth && PaneMesh->bRenderCustomDepth);
    TestFalse(TEXT("an opaque-only mesh does not"), SolidMesh->bRenderCustomDepth);
    TestFalse(TEXT("nor one whose other slot is light-like"), LampMesh->bRenderCustomDepth);
    TestFalse(TEXT("nor a left-out one"), TintedMesh->bRenderCustomDepth);
    TestTrue(TEXT("a labelled mesh keeps its custom depth"), LabelledMesh->bRenderCustomDepth);
    TestEqual(TEXT("and its stencil"), LabelledMesh->CustomDepthStencilValue, 5);
    Sensor->LeaveBranchWorld();
    TestFalse(TEXT("the last material-mode sensor out switches it off again"),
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
        Sensor->Config.SourceMode = EThermalSourceMode::Material;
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
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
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
    // The world's last material-mode sensor leaves: the slot's own material is back, the copy let go.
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
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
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
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    // A switched material whose Emissive is wired to the switch and keeps the flag, as a material saved in the material
    // editor before the tool wired it does. Another material's Specular is unwired and keeps the flag too, which is
    // harmless (the pin is a constant either way) and must be left alone.
    UMaterial* Stuck = MakeSwitchedMaterial(TEXT("RsBranchTestStuckPins"));
    UMaterialEditorOnlyData* Data = Stuck->GetEditorOnlyData();
    if (!TestNotNull(TEXT("precondition: the material has editor-only data"), Data)) { return false; }
    Data->EmissiveColor.UseConstant = 1;
    UMaterial* Unwired = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchTestUnwiredFlag"), RF_Transient);
    UMaterialEditorOnlyData* UnwiredData = Unwired->GetEditorOnlyData();
    UnwiredData->Specular.UseConstant = 1;
    TArray<EMaterialProperty> Found = RS::Thermal::Branch::SwitchedPinsDrawingTheirConstant(*Stuck);
    TestEqual(TEXT("the wired pin with the flag is found"), Found.Num(), 1);
    TestTrue(TEXT("it is Emissive"), Found.Num() == 1 && Found[0] == MP_EmissiveColor);
    TestEqual(TEXT("an unwired pin with the flag is not"), RS::Thermal::Branch::SwitchedPinsDrawingTheirConstant(*Unwired).Num(), 0);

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

    // A value typed on a pin is found, before the pin is wired and after; the engine's own default is not one.
    FLinearColor Typed;
    TestFalse(TEXT("the engine's default was typed by nobody"), RS::Thermal::Branch::TypedPinValue(*Unwired, MP_Specular, Typed));
    UnwiredData->Specular.Constant = 0.1f;
    TestTrue(TEXT("a typed scalar"), RS::Thermal::Branch::TypedPinValue(*Unwired, MP_Specular, Typed) && Typed.R == 0.1f);
    UnwiredData->BaseColor.Constant = decltype(UnwiredData->BaseColor.Constant)(FLinearColor(0.2f, 0.4f, 0.6f));
    TestFalse(TEXT("an unwired pin without the flag draws no constant"), RS::Thermal::Branch::TypedPinValue(*Unwired, MP_BaseColor, Typed));
    UnwiredData->BaseColor.UseConstant = 1;
    TestTrue(TEXT("a typed colour"), RS::Thermal::Branch::TypedPinValue(*Unwired, MP_BaseColor, Typed)
        && Typed.Equals(FLinearColor(0.2f, 0.4f, 0.6f, Typed.A), 1.0e-6f));
    TestFalse(TEXT("a wired pin nobody typed on"), RS::Thermal::Branch::TypedPinValue(*Stuck, MP_EmissiveColor, Typed));
    Data->EmissiveColor.Constant = decltype(Data->EmissiveColor.Constant)(FLinearColor(0.0f, 1.0f, 0.0f));

    const TArray<EMaterialProperty> Cleared = RS::Thermal::Branch::ClearConstantOnSwitchedPins(*Stuck);
    TestTrue(TEXT("a wired pin keeps its typed value, the flag cleared too"),
             RS::Thermal::Branch::TypedPinValue(*Stuck, MP_EmissiveColor, Typed) && Typed.G == 1.0f);
    TestTrue(TEXT("the clear reaches the wired pin only"), Cleared.Num() == 1 && Cleared[0] == MP_EmissiveColor);
    TestFalse(TEXT("the wired pin compiles its wire now"), Data->EmissiveColor.UseConstant != 0);
    TestEqual(TEXT("the clear leaves an unwired pin alone"), RS::Thermal::Branch::ClearConstantOnSwitchedPins(*Unwired).Num(), 0);
    TestTrue(TEXT("the unwired pin keeps its flag"), UnwiredData->Specular.UseConstant != 0);
    Sensor->ResolveBranchRows(*Fx.World);
    TestFalse(TEXT("after the clear it is drawn"), LeftOut());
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
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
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
    UNiagaraComponent* Sparks = NewObject<UNiagaraComponent>(FxActor);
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
    // The capture draws everything but its hidden list (CaptureBranchPass): each one not drawn is on it, the surface not.
    auto Hidden = [Sensor](const UPrimitiveComponent* C)
    {
        return Sensor->BranchHidden.ContainsByPredicate([C](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == C; });
    };
    TestFalse(TEXT("the surface is not hidden"), Hidden(Surface));
    for (const UPrimitiveComponent* C : { (const UPrimitiveComponent*)Dome, (const UPrimitiveComponent*)Smoke,
                                          (const UPrimitiveComponent*)Sparks, (const UPrimitiveComponent*)Sprite })
    {
        TestTrue(*FString::Printf(TEXT("%s is hidden"), *C->GetName()), Hidden(C));
    }

    // A switched mesh attached after the resolve, and an effect attached to a drawn surface's actor: the next resolve
    // puts the mesh on and leaves the effect off. (What makes the next capture resolve: .LateContent.)
    UStaticMeshComponent* Late = AddCube(Fx.World->SpawnActor<AActor>(), Switched);
    UNiagaraComponent* LateSparks = NewObject<UNiagaraComponent>(Surface->GetOwner());
    Surface->GetOwner()->AddInstanceComponent(LateSparks);
    LateSparks->RegisterComponent();
    Sensor->ResolveBranchRows(*Fx.World);
    TestTrue(TEXT("the next resolve puts the late mesh on"), Drawn(Late));
    TestFalse(TEXT("and leaves the late effect off"), Drawn(LateSparks));
    TestTrue(TEXT("the late effect's reason"), Reason(LateSparks).Contains(TEXT("effect")));
    TestTrue(TEXT("and hides it"), Hidden(LateSparks));

    // A registered component of no actor, which the walk never visits (as the world's debug-line batchers): a full
    // resolve finds it and hides it, a partial one keeps it hidden.
    UStaticMeshComponent* NoActor = NewObject<UStaticMeshComponent>(Fx.World);
    NoActor->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    NoActor->SetMaterial(0, Switched);
    NoActor->RegisterComponentWithWorld(Fx.World);
    TestNull(TEXT("it has no actor"), NoActor->GetOwner());
    Sensor->ResolveBranchRows(*Fx.World);
    TestFalse(TEXT("a component of no actor is not drawn"), Drawn(NoActor));
    TestTrue(TEXT("and is hidden"), Hidden(NoActor));
    TSet<TObjectKey<AActor>> OnlySurface;
    OnlySurface.Add(TObjectKey<AActor>(Surface->GetOwner()));
    Sensor->ResolveBranchRows(*Fx.World, &OnlySurface);
    TestTrue(TEXT("a partial resolve keeps it hidden"), Hidden(NoActor));
    TestFalse(TEXT("and keeps the surface off the hidden list"), Hidden(Surface));

    // A level the engine is still adding or removing: the actor iterator skips its actors, so the walk above cannot
    // have seen them, and the capture hides them itself until the level is walked (AppendActorsOfUnwalkedLevels).
    ULevel* const OnlyLevel = Fx.World->PersistentLevel;
    TArray<TObjectPtr<AActor>> OfUnwalked;
    UThermalSensor::AppendActorsOfUnwalkedLevels(*Fx.World, OfUnwalked);
    TestEqual(TEXT("a visible level's actors are not hidden by the capture"), OfUnwalked.Num(), 0);
    OnlyLevel->bIsBeingRemoved = true;
    UThermalSensor::AppendActorsOfUnwalkedLevels(*Fx.World, OfUnwalked);
    OnlyLevel->bIsBeingRemoved = false;
    TestTrue(TEXT("a level being removed: its actors are"), OfUnwalked.Contains(SpriteActor) && OfUnwalked.Contains(Surface->GetOwner()));
    OfUnwalked.Reset();
    const bool bWasVisible = OnlyLevel->bIsVisible;
    OnlyLevel->bIsVisible = false;
    UThermalSensor::AppendActorsOfUnwalkedLevels(*Fx.World, OfUnwalked);
    OnlyLevel->bIsVisible = bWasVisible;
    TestTrue(TEXT("a level not visible yet: its actors are"), OfUnwalked.Contains(SpriteActor) && OfUnwalked.Contains(Surface->GetOwner()));
    NoActor->UnregisterComponent();
    Sensor->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchMixedComponentTest,
    "RealisticSensors.Thermal.BranchMode.MixedComponent",
    TestFlags)
bool FRSThermalBranchMixedComponentTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    UMaterial* Surface = MakeSwitchedMaterial(TEXT("RsBranchMixSurface"));
    UMaterial* Glow = MakeSwitchedMaterial(TEXT("RsBranchMixGlow"), BLEND_Additive);
    UMaterial* PlainGlow = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchMixPlainGlow"), RF_Transient);
    PlainGlow->BlendMode = BLEND_Additive;
    UMaterial* Holdout = MakeSwitchedMaterial(TEXT("RsBranchMixHoldout"), BLEND_AlphaHoldout);
    UMaterial* Sky = MakeSwitchedMaterial(TEXT("RsBranchMixSky"));
    Sky->bIsSky = true;

    UStaticMeshComponent* Mixed = AddTwoSlotMesh(Fx.World->SpawnActor<AActor>(), Surface, Glow);
    UStaticMeshComponent* Unswitched = AddTwoSlotMesh(Fx.World->SpawnActor<AActor>(), Surface, PlainGlow);
    UStaticMeshComponent* HoldoutMix = AddTwoSlotMesh(Fx.World->SpawnActor<AActor>(), Surface, Holdout);
    UStaticMeshComponent* SkyMix = AddTwoSlotMesh(Fx.World->SpawnActor<AActor>(), Surface, Sky);
    UStaticMeshComponent* AllLight = AddTwoSlotMesh(Fx.World->SpawnActor<AActor>(), Glow, Glow);

    TestNull(TEXT("one light-like slot among surface slots does not make a component not a surface"),
             RS::Thermal::NonSurfaceReason(*Mixed));
    TestNull(TEXT("nor one sky slot among them"), RS::Thermal::NonSurfaceReason(*SkyMix));
    TestNotNull(TEXT("every slot light-like: not a surface"), RS::Thermal::NonSurfaceReason(*AllLight));

    FWarningCounter LeftOutWarnings(TEXT("left out of the thermal picture"));
    Sensor->ResolveBranchRows(*Fx.World);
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
    TestTrue(TEXT("the mixed component is drawn: its surface slot, and its switched light-like slot adds nothing"),
             Drawn(Mixed));
    TestEqual(TEXT("and it is not on the left-out list"), Reason(Mixed), FString());
    TestFalse(TEXT("a light-like slot with no switch leaves its component out"), Drawn(Unswitched));
    TestTrue(TEXT("named by its slot"), Reason(Unswitched).Contains(TEXT("slot 1 is light-like")));
    TestFalse(TEXT("an alpha holdout slot among surface slots leaves its component out"), Drawn(HoldoutMix));
    TestTrue(TEXT("named by its slot"), Reason(HoldoutMix).Contains(TEXT("slot 1 is an alpha holdout")));
    TestFalse(TEXT("a sky slot among surface slots leaves its component out"), Drawn(SkyMix));
    TestTrue(TEXT("named by its slot"), Reason(SkyMix).Contains(TEXT("slot 1 is the sky")));
    TestFalse(TEXT("a component all light-like is not drawn"), Drawn(AllLight));
    TestTrue(TEXT("the three left out are told in the left-out Warning"), LeftOutWarnings.Num() > 0);

    // Not a surface on a tagged or labelled actor: a Warning (its tag does not make it one); marked not a surface on
    // purpose, or on an actor with neither: no Warning.
    const FString LabelPrefix = USensorWorldSubsystem::ResolveLabelTagPrefix(Sensor).TrimStartAndEnd();
    if (!TestFalse(TEXT("precondition: the world has a label tag prefix"), LabelPrefix.IsEmpty())) { return false; }
    AActor* Labelled = Fx.World->SpawnActor<AActor>();
    Labelled->Tags.Add(FName(*(LabelPrefix + TEXT("Lamp"))));
    AddCube(Labelled, Glow);
    AActor* Marked = Fx.World->SpawnActor<AActor>();
    Marked->Tags.Add(FName(*(LabelPrefix + TEXT("Lamp"))));
    Marked->Tags.Add(RS::Thermal::NotSurfaceTag);
    UStaticMeshComponent* MarkedCube = AddCube(Marked, Surface);
    TestTrue(TEXT("the tag marks a surface as not one"),
             FString(RS::Thermal::NonSurfaceReason(*MarkedCube)).Contains(TEXT("RS_ThermalNotSurface")));
    FWarningCounter TaggedWarnings(TEXT("tagged or labelled"));
    FWarningCounter MarkedNamed(Marked->GetName());
    Sensor->ResolveBranchRows(*Fx.World);
    TestEqual(TEXT("a labelled light-like object is told in a Warning"), TaggedWarnings.Num(), 1);
    TestEqual(TEXT("one marked not a surface is not"), MarkedNamed.Num(), 0);
    TestFalse(TEXT("the marked surface is not drawn"), Drawn(MarkedCube));
    TestTrue(TEXT("its reason names the tag"), Reason(MarkedCube).Contains(TEXT("RS_ThermalNotSurface")));

    // The engine's stock sky sphere: its material has no sky flag, its actor is known by class.
    UMaterialInterface* StockSky = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Engine/EngineSky/M_Sky_Panning_Clouds2.M_Sky_Panning_Clouds2"));
    UMaterialInterface* StockSkyInstance = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Engine/EngineSky/M_Sky_Panning_Clouds2_Inst.M_Sky_Panning_Clouds2_Inst"));
    if (!TestNotNull(TEXT("precondition: the engine's stock sky material"), StockSky)) { return false; }
    TestTrue(TEXT("the stock sky material is the sky"), RS::Thermal::IsSkyMaterial(*StockSky));
    if (StockSkyInstance) { TestTrue(TEXT("so is its instance"), RS::Thermal::IsSkyMaterial(*StockSkyInstance)); }
    UStaticMeshComponent* SkyCube = AddCube(Fx.World->SpawnActor<AActor>(), StockSky);
    TestTrue(TEXT("a mesh drawn with it is not a surface"),
             FString(RS::Thermal::NonSurfaceReason(*SkyCube)).Contains(TEXT("sky")));
    UClass* SkySphereClass = LoadClass<AActor>(nullptr, TEXT("/Engine/EngineSky/BP_Sky_Sphere.BP_Sky_Sphere_C"));
    if (TestNotNull(TEXT("precondition: the stock sky sphere's class"), SkySphereClass))
    {
        AActor* SkySphere = Fx.World->SpawnActor<AActor>(SkySphereClass);
        TArray<UPrimitiveComponent*> Prims;
        if (SkySphere) { SkySphere->GetComponents<UPrimitiveComponent>(Prims); }
        TestTrue(TEXT("the stock sky sphere has a component"), Prims.Num() > 0);
        for (const UPrimitiveComponent* P : Prims)
        {
            TestTrue(*FString::Printf(TEXT("%s of the stock sky sphere is not a surface"), *P->GetName()),
                     FString(RS::Thermal::NonSurfaceReason(*P)).Contains(TEXT("stock sky sphere")));
        }
    }
    Sensor->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchLateContentTest,
    "RealisticSensors.Thermal.BranchMode.LateContent",
    TestFlags)
bool FRSThermalBranchLateContentTest::RunTest(const FString& Parameters)
{
    // What makes the next capture resolve rows again: an actor spawned (the world's dispatch rescans it a tick later:
    // RescanActor), and a level added to the sensor's world, whose actors are walked and no others. Then, and when a
    // level went, the components of no actor are gathered again. A level of another world changes nothing.
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchLateSurface"));
    AddCube(Fx.World->SpawnActor<AActor>(), Switched);
    Sensor->ResolveBranchRows(*Fx.World);
    TestFalse(TEXT("precondition: resolved"), Sensor->bBranchRowsDirty);

    AActor* Spawned = Fx.World->SpawnActor<AActor>();
    AddCube(Spawned, Switched);
    Sensor->RescanActor(Spawned);
    TestTrue(TEXT("a spawned actor's rescan makes the next capture resolve it"),
             !Sensor->bBranchRowsDirty && Sensor->BranchTouchedActors.Contains(TObjectKey<AActor>(Spawned)));
    Sensor->ResolveStaleBranchRows(*Fx.World);
    TestTrue(TEXT("precondition: nothing left to resolve"), Sensor->BranchRowsMatchWorld(*Fx.World));

    // A level of one actor, and a component of no actor registered with it, as a level's brushes are.
    ULevel* const Level = NewObject<ULevel>(Fx.World);
    Level->Actors = { Spawned };
    auto OfNoActor = [&Fx, Switched]()
    {
        UStaticMeshComponent* const Mesh = NewObject<UStaticMeshComponent>(Fx.World);
        Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
        Mesh->SetMaterial(0, Switched);
        Mesh->RegisterComponentWithWorld(Fx.World);
        return Mesh;
    };
    auto IsHidden = [Sensor](UPrimitiveComponent* const Prim) { return Sensor->BranchHidden.Contains(TWeakObjectPtr<UPrimitiveComponent>(Prim)); };
    UStaticMeshComponent* const Brush = OfNoActor();
    Sensor->HandleLevelAdded(Level, Fx.World);
    TestTrue(TEXT("a level added: its actor is walked, no other"),
             !Sensor->bBranchRowsDirty && Sensor->BranchTouchedActors.Num() == 1 && Sensor->BranchTouchedActors.Contains(TObjectKey<AActor>(Spawned)));
    Sensor->ResolveStaleBranchRows(*Fx.World);
    TestTrue(TEXT("... and what came with it and is no actor's is kept out of the picture"), IsHidden(Brush));

    UStaticMeshComponent* const Later = OfNoActor();
    Sensor->HandleLevelRemoved(Level, Fx.World);
    TestTrue(TEXT("a level gone: no actor of the others is walked"), !Sensor->bBranchRowsDirty && Sensor->BranchTouchedActors.Num() == 0);
    TestFalse(TEXT("... and the rows are not as the world is"), Sensor->BranchRowsMatchWorld(*Fx.World));
    Sensor->ResolveStaleBranchRows(*Fx.World);
    TestTrue(TEXT("... until what is no actor's was gathered again"), IsHidden(Later) && Sensor->BranchRowsMatchWorld(*Fx.World));
    Brush->DestroyComponent();
    Later->DestroyComponent();

    UWorld* Other = UWorld::CreateWorld(EWorldType::Game, false, TEXT("RsBranchLateOther"));
    Sensor->HandleLevelAdded(Other->PersistentLevel, Other);
    Sensor->HandleLevelRemoved(Other->PersistentLevel, Other);
    TestTrue(TEXT("another world's levels change nothing"), Sensor->BranchRowsMatchWorld(*Fx.World));
    Other->DestroyWorld(false);
    Sensor->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchLandscapeDirectReadTest,
    "RealisticSensors.Thermal.BranchMode.LandscapeDirectRead",
    TestFlags)
bool FRSThermalBranchLandscapeDirectReadTest::RunTest(const FString& Parameters)
{
    // A landscape's thermal look must read MPC_ThermalScene through MF_ThermalScene only (the table's scene line):
    // DirectCollectionRead names a direct read in the material's own graph and in a function it calls, and none in
    // MF_ThermalScene itself. ResolveBranchRows leaves such a landscape out with it.
    UMaterialParameterCollection* Mpc = LoadObject<UMaterialParameterCollection>(nullptr,
        TEXT("/RealisticSensors/Materials/MPC_ThermalScene.MPC_ThermalScene"));
    UMaterialFunction* Scene = LoadObject<UMaterialFunction>(nullptr,
        TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_ThermalScene.MF_ThermalScene"));
    UMaterialFunction* Thermalize = LoadObject<UMaterialFunction>(nullptr,
        TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_Thermalize.MF_Thermalize"));
    if (!TestNotNull(TEXT("precondition: MPC_ThermalScene"), Mpc) || !TestNotNull(TEXT("and MF_ThermalScene"), Scene)
        || !TestNotNull(TEXT("and MF_Thermalize"), Thermalize))
    {
        return false;
    }
    auto MakeMaterial = [](const TCHAR* Name) { return NewObject<UMaterial>(GetTransientPackage(), Name, RF_Transient); };
    auto Call = [](UMaterial* Mat, UMaterialFunctionInterface* Fn)
    {
        UMaterialExpressionMaterialFunctionCall* C = NewObject<UMaterialExpressionMaterialFunctionCall>(Mat);
        C->MaterialFunction = Fn;
        Mat->GetExpressionCollection().AddExpression(C);
    };

    UMaterial* Direct = MakeMaterial(TEXT("RsBranchLandDirect"));
    Call(Direct, Thermalize);
    UMaterialExpressionCollectionParameter* Read = NewObject<UMaterialExpressionCollectionParameter>(Direct);
    Read->Collection = Mpc;
    Read->ParameterName = FName(TEXT("Land_BaseT_C"));
    Direct->GetExpressionCollection().AddExpression(Read);
    TestEqual(TEXT("a direct read of the collection is named"),
              RS::Thermal::Branch::DirectCollectionRead(*Direct, Mpc), FString(TEXT("Land_BaseT_C")));

    UMaterial* Routed = MakeMaterial(TEXT("RsBranchLandRouted"));
    Call(Routed, Thermalize);
    Call(Routed, Scene);
    TestEqual(TEXT("the plugin's landscape functions read the collection through MF_ThermalScene only"),
              RS::Thermal::Branch::DirectCollectionRead(*Routed, Mpc), FString());
    UMaterial* ThroughScene = MakeMaterial(TEXT("RsBranchLandScene"));
    Call(ThroughScene, Scene);
    TestEqual(TEXT("MF_ThermalScene's own reads are not direct ones"),
              RS::Thermal::Branch::DirectCollectionRead(*ThroughScene, Mpc), FString());
    UMaterial* Core = MakeMaterial(TEXT("RsBranchLandCore"));
    Call(Core, LoadObject<UMaterialFunction>(nullptr,
        TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_ThermalCore.MF_ThermalCore")));
    Call(Core, LoadObject<UMaterialFunction>(nullptr,
        TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_SunShadowVis.MF_SunShadowVis")));
    TestEqual(TEXT("nor do the sun's functions read it directly (the sun is in the scene line too)"),
              RS::Thermal::Branch::DirectCollectionRead(*Core, Mpc), FString());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchHideTest,
    "RealisticSensors.Thermal.BranchMode.HideShowsWhatThePassDraws",
    TestFlags)
bool FRSThermalBranchHideTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestHide"));
    AActor* BoundActor = Fx.World->SpawnActor<AActor>();
    BoundActor->Tags.Add(FName(TEXT("RS_Thermal=45")));
    UStaticMeshComponent* Bound = AddCube(BoundActor, Switched);
    UStaticMeshComponent* Untagged = AddCube(Fx.World->SpawnActor<AActor>(), Switched);

    UTestRenderNotingThermalSensor* S = NewObject<UTestRenderNotingThermalSensor>(Fx.HostActor, TEXT("BranchHide"));
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    S->Config.SourceMode = EThermalSourceMode::Material;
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
    FRSThermalBranchAttributesFromAnyNodeTest,
    "RealisticSensors.Thermal.BranchMode.AttributesFromAnyNode",
    TestFlags)
bool FRSThermalBranchAttributesFromAnyNodeTest::RunTest(const FString& Parameters)
{
    // A material whose attributes come from a function call or a blend, not a Make node: the scene tool puts the
    // switch between them and the attributes pin with a Break and a Set node (WireSwitchAroundAttributes). Before, no
    // switched pin is fed by the switch; after, every one is, the Set node passes the source's own attributes on through
    // its first input and sets those six only (a normal, a cut-out, offsets stay the source's), and a see-through one's
    // Opacity no longer bypasses the switch.
    UMaterialFunction* SwitchFn = LoadObject<UMaterialFunction>(nullptr,
        TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_SensorSwitch.MF_SensorSwitch"));
    UMaterialFunction* Thermalize = LoadObject<UMaterialFunction>(nullptr,
        TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_Thermalize.MF_Thermalize"));
    if (!TestNotNull(TEXT("precondition: MF_SensorSwitch"), SwitchFn) || !TestNotNull(TEXT("and a function that gives attributes"), Thermalize))
    {
        return false;
    }
    auto Add = [](UMaterial* Mat, UMaterialExpression* E) { Mat->GetExpressionCollection().AddExpression(E); return E; };
    auto Try = [&](const TCHAR* Shape, UMaterial* Mat, UMaterialExpression* Source, const int32 SourceOut)
    {
        Mat->bUseMaterialAttributes = true;
        Mat->GetEditorOnlyData()->MaterialAttributes.Connect(SourceOut, Source);
        TestEqual(FString::Printf(TEXT("%s: before, no switched pin is fed by the switch"), Shape),
                  RS::Thermal::Branch::SwitchedPinsNotFedBySwitch(*Mat).Num(), 6);
        TestTrue(FString::Printf(TEXT("%s: before, its Opacity bypasses the switch"), Shape),
                 RS::Thermal::Branch::OpacityBypassesSwitch(*Mat));
        UMaterialExpressionMaterialFunctionCall* Switch = NewObject<UMaterialExpressionMaterialFunctionCall>(Mat);
        Add(Mat, Switch);
        Switch->SetMaterialFunction(SwitchFn);
        UMaterialExpression* Break = Add(Mat, NewObject<UMaterialExpressionBreakMaterialAttributes>(Mat));
        UMaterialExpressionSetMaterialAttributes* Set = NewObject<UMaterialExpressionSetMaterialAttributes>(Mat);
        Add(Mat, Set);
        const FString Why = URsThermalBranchPinLibrary::WireSwitchAroundAttributes(Mat, Break, Switch, Set);
        TestEqual(FString::Printf(TEXT("%s: wired"), Shape), Why, FString());
        TestEqual(FString::Printf(TEXT("%s: after, the switch feeds every switched pin"), Shape),
                  RS::Thermal::Branch::SwitchedPinsNotFedBySwitch(*Mat).Num(), 0);
        TestFalse(FString::Printf(TEXT("%s: after, its Opacity comes through the switch"), Shape),
                  RS::Thermal::Branch::OpacityBypassesSwitch(*Mat));
        TestTrue(FString::Printf(TEXT("%s: the attributes pin reads the Set node"), Shape),
                 Mat->GetEditorOnlyData()->MaterialAttributes.Expression == Set);
        TestTrue(FString::Printf(TEXT("%s: which passes the source's own attributes on"), Shape),
                 Set->Inputs.Num() > 0 && Set->Inputs[0].Expression == Source && Set->Inputs[0].OutputIndex == SourceOut);
        TestEqual(FString::Printf(TEXT("%s: and sets the six switched ones only (a normal, a cut-out, offsets stay the source's)"), Shape),
                  Set->AttributeSetTypes.Num(), 6);
        TestFalse(FString::Printf(TEXT("%s: a normal is not among them"), Shape),
                  Set->AttributeSetTypes.Contains(FMaterialAttributeDefinitionMap::GetID(MP_Normal)));
        TestFalse(FString::Printf(TEXT("%s: a second wiring is refused"), Shape),
                  URsThermalBranchPinLibrary::WireSwitchAroundAttributes(Mat, Break, Switch, Set).IsEmpty());
    };

    UMaterial* FromCall = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchTestAttrCall"), RF_Transient);
    FromCall->BlendMode = BLEND_Translucent;
    UMaterialExpressionMaterialFunctionCall* Call = NewObject<UMaterialExpressionMaterialFunctionCall>(FromCall);
    Add(FromCall, Call);
    Call->SetMaterialFunction(Thermalize);
    int32 CallOut = INDEX_NONE;
    for (int32 i = 0; i < Call->GetOutputs().Num(); ++i)
    {
        if (Call->IsResultMaterialAttributes(i)) { CallOut = i; break; }
    }
    if (!TestTrue(TEXT("precondition: the function has an attributes output"), CallOut != INDEX_NONE)) { return false; }
    Try(TEXT("a function call"), FromCall, Call, CallOut);

    UMaterial* FromBlend = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchTestAttrBlend"), RF_Transient);
    FromBlend->BlendMode = BLEND_Translucent;
    UMaterialExpressionBlendMaterialAttributes* Blend = NewObject<UMaterialExpressionBlendMaterialAttributes>(FromBlend);
    Add(FromBlend, Blend);
    UMaterialExpressionMakeMaterialAttributes* A = NewObject<UMaterialExpressionMakeMaterialAttributes>(FromBlend);
    UMaterialExpressionMakeMaterialAttributes* B = NewObject<UMaterialExpressionMakeMaterialAttributes>(FromBlend);
    Add(FromBlend, A);
    Add(FromBlend, B);
    Blend->A.Connect(0, A);
    Blend->B.Connect(0, B);
    Try(TEXT("a blend"), FromBlend, Blend, 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchSceneChangesTest,
    "RealisticSensors.Thermal.BranchMode.SceneChanges",
    TestFlags)
bool FRSThermalBranchSceneChangesTest::RunTest(const FString& Parameters)
{
    // The engine tells no one of a mesh attached to an actor already in the world, nor of SetMaterial or SetStaticMesh
    // on a live component: each capture's check (NoteBranchSceneChanges) finds them, and the next resolve draws the
    // attached mesh and leaves out a component that now draws a material with no switch. A world that did not change
    // makes no resolve.
    RealisticSensorsTests::FControllerFixture Fx;
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestSceneSwitched"));
    UMaterial* Plain = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchTestScenePlain"), RF_Transient);
    UThermalSensor* S = NewObject<UThermalSensor>(Fx.HostActor, TEXT("BranchScene"));
    S->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    AActor* Live = Fx.World->SpawnActor<AActor>();
    UStaticMeshComponent* First = AddCube(Live, Switched);
    auto Drawn = [S](const UPrimitiveComponent* C)
    {
        return S->BranchDrawn.ContainsByPredicate([C](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == C; });
    };
    // The next capture resolves: every actor, or the actors the check found changed.
    auto Stale = [S, &Fx]()
    {
        S->bBranchRowsDirty = false;
        S->BranchTouchedActors.Reset();
        S->NoteBranchSceneChanges(*Fx.World);
        return S->bBranchRowsDirty || S->BranchTouchedActors.Num() > 0;
    };

    S->ResolveBranchRows(*Fx.World);
    TestTrue(TEXT("precondition: the live actor's cube is drawn"), Drawn(First));
    TestFalse(TEXT("a world that did not change: no resolve"), Stale());

    UStaticMeshComponent* Attached = AddCube(Live, Switched);
    TestTrue(TEXT("(a) a mesh attached to an actor already in the world: the next capture resolves"), Stale());
    S->ResolveBranchRows(*Fx.World);
    TestTrue(TEXT("(a) ... and draws it"), Drawn(Attached));
    TestFalse(TEXT("after that resolve the world is as resolved"), Stale());

    AddExpectedMessagePlain(TEXT("1 component(s) left out of the thermal picture"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    First->SetMaterial(0, Plain);
    TestTrue(TEXT("(b) a material replaced on a drawn component: the next capture resolves"), Stale());
    S->ResolveBranchRows(*Fx.World);
    TestFalse(TEXT("(b) ... and a material with no switch leaves it out, never drawn"), Drawn(First));
    TestTrue(TEXT("(b) ... on the left-out list"),
             S->BranchLeftOut.ContainsByPredicate([First](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == First; }));
    First->SetMaterial(0, Switched);
    TestTrue(TEXT("(b) its own material put back: the next capture resolves"), Stale());
    S->ResolveBranchRows(*Fx.World);
    TestTrue(TEXT("(b) ... and draws it again"), Drawn(First));

    Attached->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere")));
    TestTrue(TEXT("(b) a mesh replaced on a live component: the next capture resolves"), Stale());
    S->ResolveBranchRows(*Fx.World);
    Attached->SetVisibility(false);
    TestTrue(TEXT("a drawn component hidden: the next capture resolves"), Stale());
    S->ResolveBranchRows(*Fx.World);
    Attached->SetVisibility(true);
    TestTrue(TEXT("a hidden component shown: the next capture resolves"), Stale());
    S->ResolveBranchRows(*Fx.World);
    TestTrue(TEXT("... and draws it"), Drawn(Attached));
    Attached->DestroyComponent();
    TestTrue(TEXT("a component taken away: the next capture resolves"), Stale());
    S->ResolveBranchRows(*Fx.World);

    // A setting of the sensor or of its library changed while it runs: every row is resolved again.
    S->Config.UntaggedFallback = S->Config.UntaggedFallback == EUntaggedFallback::Hide ? EUntaggedFallback::Ambient
                                                                                       : EUntaggedFallback::Hide;
    S->bBranchRowsDirty = false;
    S->NoteBranchSceneChanges(*Fx.World);
    TestTrue(TEXT("a sensor setting changed: every row is resolved again"), S->bBranchRowsDirty);
    TestTrue(TEXT("... and says why"), S->BranchRowsDirtyReasons.ContainsByPredicate([](const TCHAR* Reason)
        { return FCString::Strcmp(Reason, TEXT("a setting of the sensor or its library changed")) == 0; }));
    S->ResolveBranchRows(*Fx.World);
    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    S->Config.MaterialLibrary = Lib;
    S->bBranchRowsDirty = false;
    S->NoteBranchSceneChanges(*Fx.World);
    TestTrue(TEXT("a library given: every row is resolved again"), S->bBranchRowsDirty);
    S->ResolveBranchRows(*Fx.World);
    TestFalse(TEXT("... and then nothing is stale"), Stale());
    FMaterialTypeEntry Brick;
    Brick.TypeName = FName("Brick");
    Lib->Types.Add(Brick);
    S->bBranchRowsDirty = false;
    S->NoteBranchSceneChanges(*Fx.World);
    TestTrue(TEXT("a type added to the library: every row is resolved again"), S->bBranchRowsDirty);
    S->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchSceneHashCostTest,
    "RealisticSensors.Thermal.BranchMode.SceneHashCost",
    TestFlags)
bool FRSThermalBranchSceneHashCostTest::RunTest(const FString& Parameters)
{
    // What the per-capture check costs (UThermalSensor::SceneComponentsHash): a world of 100 actors with 100 cubes each,
    // 10,000 components; the time is told, not judged (it is the machine's), and the hash is the same twice and
    // changes with one material.
    RealisticSensorsTests::FControllerFixture Fx;
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestHashCost"));
    UStaticMeshComponent* One = nullptr;
    for (int32 a = 0; a < 100; ++a)
    {
        AActor* Actor = Fx.World->SpawnActor<AActor>();
        for (int32 c = 0; c < 100; ++c) { One = AddCube(Actor, Switched); }
    }
    const uint64 H0 = UThermalSensor::SceneComponentsHash(*Fx.World);
    TArray<double> Ms;
    for (int32 k = 0; k < 21; ++k)
    {
        const double T0 = FPlatformTime::Seconds();
        const uint64 H = UThermalSensor::SceneComponentsHash(*Fx.World);
        Ms.Add(1000.0 * (FPlatformTime::Seconds() - T0));
        TestEqual(TEXT("the same world, the same hash"), H, H0);
    }
    Ms.Sort();
    UE_LOG(LogTemp, Display, TEXT("SceneHashCost: 10000 mesh components, hash median %.3f ms, max %.3f ms (21 runs)"),
           Ms[10], Ms.Last());
    AddInfo(FString::Printf(TEXT("10000 mesh components: median %.3f ms, max %.3f ms"), Ms[10], Ms.Last()));
    One->SetMaterial(0, NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchTestHashCostPlain"), RF_Transient));
    TestNotEqual(TEXT("one material replaced among 10000 components changes it"),
                 UThermalSensor::SceneComponentsHash(*Fx.World), H0);

    // A city's components: 50,000 Nanite meshes of six slots (500 actors of 100). Asking a Nanite mesh component for a
    // slot's material audits every slot of it (the Nanite override, UStaticMeshComponent::GetMaterial), so a check that
    // asks for each slot grows with the slots squared. Beside it, in turn, a plain walk of the same components that reads
    // one field (the mesh) and one material pointer per slot: the ratio of the two medians of 11 is the hash's own cost,
    // whatever the machine. Judged: 3 or less. Measured 1.30 to 1.35 on one machine (hash 4 to 5 ms, Unreal 5.8.4) and 1.38
    // and 1.39 on another (17 ms, 5.9.0); a hash that asks GetMaterial for each slot: 11.2 (39 ms, 5.8.4).
    RealisticSensorsTests::FControllerFixture City;
    UStaticMesh* Six = MakeBuiltMesh(/*Drawn*/ 6, /*Slots*/ 6, /*bNanite*/ true);
    AddInfo(FString::Printf(TEXT("the six-slot mesh carries Nanite data: %s"), Six->HasValidNaniteData() ? TEXT("yes") : TEXT("no")));
    UStaticMeshComponent* NaniteOne = nullptr;
    for (int32 a = 0; a < 500; ++a)
    {
        AActor* Actor = City.World->SpawnActor<AActor>();
        for (int32 c = 0; c < 100; ++c)
        {
            UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(Actor);
            Comp->SetStaticMesh(Six);
            for (int32 Slot = 0; Slot < 6; ++Slot) { Comp->SetMaterial(Slot, Switched); }
            Actor->AddInstanceComponent(Comp);
            Comp->RegisterComponent();
            NaniteOne = Comp;
        }
    }
    AddInfo(FString::Printf(TEXT("a component of it draws through Nanite here: %s"),
                            NaniteOne && NaniteOne->UseNaniteOverrideMaterials() ? TEXT("yes") : TEXT("no")));
    const uint64 N0 = UThermalSensor::SceneComponentsHash(*City.World);
    TArray<double> NaniteMs, WalkMs;
    int64 Walked = 0;
    UPTRINT Read = 0;   // used below, so the walk is not optimised away
    for (int32 k = 0; k < 11; ++k)
    {
        const double W0 = FPlatformTime::Seconds();
        for (TActorIterator<AActor> It(City.World); It; ++It)
        {
            It->ForEachComponent<UStaticMeshComponent>(/*bIncludeFromChildActors=*/false, [&Walked, &Read](UStaticMeshComponent* Comp)
            {
                ++Walked;
                Read ^= UPTRINT(Comp->GetStaticMesh().Get());
                for (const TObjectPtr<UMaterialInterface>& Own : Comp->OverrideMaterials) { Read += UPTRINT(Own.Get()); }
            });
        }
        const double T0 = FPlatformTime::Seconds();
        UThermalSensor::SceneComponentsHash(*City.World);
        NaniteMs.Add(1000.0 * (FPlatformTime::Seconds() - T0));
        WalkMs.Add(1000.0 * (T0 - W0));
    }
    NaniteMs.Sort();
    WalkMs.Sort();
    TestTrue(TEXT("the plain walk meets the same 50,000 components"), Walked == 11 * 50000 && Read != 0);
    const FString Told = FString::Printf(TEXT("SceneHashCost: 50000 Nanite mesh components of 6 slots, hash median %.3f ms, max %.3f ms (11 runs)"),
                                         NaniteMs[5], NaniteMs.Last());
    UE_LOG(LogTemp, Display, TEXT("%s"), *Told);
    AddInfo(Told);
    const double HashPerWalk = NaniteMs[5] / FMath::Max(WalkMs[5], 1.0e-6);
    const FString Ratio = FString::Printf(TEXT("SceneHashCost: hash median %.3f ms, plain walk median %.3f ms, ratio hash / walk %.2f"),
                                          NaniteMs[5], WalkMs[5], HashPerWalk);
    UE_LOG(LogTemp, Display, TEXT("%s"), *Ratio);
    AddInfo(Ratio);
    TestTrue(FString::Printf(TEXT("the check costs 3 plain walks or less at 50,000 such components (%.2f)"), HashPerWalk), HashPerWalk <= 3.0);
    NaniteOne->SetMaterial(5, NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchTestHashCostNanitePlain"), RF_Transient));
    TestNotEqual(TEXT("one slot's material replaced among them changes it"), UThermalSensor::SceneComponentsHash(*City.World), N0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchChangeCostTest,
    "RealisticSensors.Thermal.BranchMode.ChangeCost",
    TestFlags)
bool FRSThermalBranchChangeCostTest::RunTest(const FString& Parameters)
{
    // A picture's branch stages on the game thread, as CaptureBranchPass runs them (the check of the world,
    // NoteBranchSceneChanges; the rows, ResolveBranchRows when the world changed, then UpdateBranchWorldRows), in a
    // world of N mesh components (N / 100 actors of 100 cubes): (a) nothing changes between pictures, (b) one component
    // comes or goes before every picture, as crowds and traffic do, (c) a level of ten actors comes or goes before every
    // picture, as a camera's drive through a city makes them. Each actor has a value set of its own. The times are told,
    // not judged (they are the machine's).
    for (const int32 N : { 10000, 50000 })
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UMaterial* Switched = MakeSwitchedMaterial(*FString::Printf(TEXT("RsBranchTestChangeCost%d"), N));
        UThermalSensor* S = NewObject<UThermalSensor>(Fx.HostActor, TEXT("BranchChangeCost"));
        S->Config.SourceMode = EThermalSourceMode::Material;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        auto AddBlock = [&Fx, Switched]()
        {
            AActor* const Actor = Fx.World->SpawnActor<AActor>();
            Actor->Tags.Add(FName(TEXT("RS_Thermal=40")));
            for (int32 c = 0; c < 100; ++c) { AddCube(Actor, Switched); }
            return Actor;
        };
        for (int32 a = 0; a < N / 100; ++a)
        {
            AddBlock();
        }
        double SceneMs = 0.0, RowsMs = 0.0;
        auto Picture = [S, &Fx, &SceneMs, &RowsMs]()
        {
            const double T0 = FPlatformTime::Seconds();
            S->NoteBranchSceneChanges(*Fx.World);
            const double T1 = FPlatformTime::Seconds();
            S->ResolveStaleBranchRows(*Fx.World);
            S->UpdateBranchWorldRows(*Fx.World);
            const double T2 = FPlatformTime::Seconds();
            SceneMs = 1000.0 * (T1 - T0);
            RowsMs = 1000.0 * (T2 - T1);
            return SceneMs + RowsMs;
        };
        S->Rescan();   // the tags' value sets
        Picture();     // the first resolve
        TArray<double> Still, Changing, StillScene, ChangingScene, ChangingRows;
        for (int32 k = 0; k < 11; ++k)
        {
            Still.Add(Picture());
            StillScene.Add(SceneMs);
        }
        AActor* Comer = nullptr;
        for (int32 k = 0; k < 11; ++k)
        {
            if (Comer)
            {
                Comer->Destroy();
                Comer = nullptr;
            }
            else
            {
                Comer = Fx.World->SpawnActor<AActor>();
                AddCube(Comer, Switched);
            }
            Changing.Add(Picture());
            ChangingScene.Add(SceneMs);
            ChangingRows.Add(RowsMs);
            TestFalse(TEXT("the rows are resolved after each picture"), S->bBranchRowsDirty);
        }
        ULevel* const Level = NewObject<ULevel>(Fx.World);
        TArray<double> Streaming;
        for (int32 k = 0; k < 12; ++k)
        {
            if (Level->Actors.Num() > 0)
            {
                for (AActor* const Actor : Level->Actors) { Actor->Destroy(); }
                S->HandleLevelRemoved(Level, Fx.World);
                Level->Actors.Reset();
            }
            else
            {
                for (int32 i = 0; i < 10; ++i) { Level->Actors.Add(AddBlock()); }
                S->HandleLevelAdded(Level, Fx.World);
            }
            Streaming.Add(Picture());
        }
        // For comparison: what every one of those pictures cost when any change walked every actor.
        TArray<double> FullWalk;
        for (int32 k = 0; k < 5; ++k)
        {
            S->bBranchRowsDirty = true;
            const double T0 = FPlatformTime::Seconds();
            S->ResolveStaleBranchRows(*Fx.World);
            S->UpdateBranchWorldRows(*Fx.World);
            FullWalk.Add(1000.0 * (FPlatformTime::Seconds() - T0));
        }
        for (TArray<double>* A : { &Still, &Changing, &StillScene, &ChangingScene, &ChangingRows, &Streaming, &FullWalk }) { A->Sort(); }
        const FString Told = FString::Printf(
            TEXT("ChangeCost: %d mesh components, per picture (median / max of 11, ms): (a) nothing changes %.3f / %.3f ")
            TEXT("(the check %.3f); (b) one component comes or goes %.3f / %.3f (the check %.3f, the rows %.3f / %.3f); ")
            TEXT("(c) a level of ten actors comes or goes %.3f / %.3f (of 12); ")
            TEXT("the rows of a walk of every actor, median of 5: %.3f"),
            N, Still[5], Still.Last(), StillScene[5], Changing[5], Changing.Last(), ChangingScene[5], ChangingRows[5],
            ChangingRows.Last(), Streaming[6], Streaming.Last(), FullWalk[2]);
        UE_LOG(LogTemp, Display, TEXT("%s"), *Told);
        AddInfo(Told);
        S->LeaveBranchWorld();
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchChangedActorsOnlyTest,
    "RealisticSensors.Thermal.BranchMode.ChangedActorsOnly",
    TestFlags)
bool FRSThermalBranchChangedActorsOnlyTest::RunTest(const FString& Parameters)
{
    // A change of a few actors walks those actors alone (ResolveBranchRows with OnlyActors), every other component as
    // the last resolve left it. What that leaves must equal what a walk of every actor leaves, after every kind of
    // change the capture meets: the capture's lists, each component's key and row, the index picture, the lines, the
    // member counts and the world's hash.
    RealisticSensorsTests::FControllerFixture Fx;
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestChangedSteel"));
    UMaterial* Other = MakeSwitchedMaterial(TEXT("RsBranchTestChangedOther"));
    UMaterial* Plain = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchTestChangedPlain"), RF_Transient);
    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    FMaterialTypeEntry Steel;
    Steel.TypeName = FName("Steel");
    Lib->Types = { Steel };
    FMaterialBinding Binding;
    Binding.Material = Switched;
    Binding.TypeName = FName("Steel");
    Lib->MaterialBindings = { Binding };

    TArray<AActor*> Actors;
    for (int32 a = 0; a < 6; ++a)
    {
        AActor* Actor = Fx.World->SpawnActor<AActor>();
        if (a % 2 == 0) { Actor->Tags.Add(FName(*FString::Printf(TEXT("RS_Thermal=%d"), 40 + 5 * a))); }
        AddCube(Actor, Switched);
        AddCube(Actor, a % 3 == 0 ? Other : Switched);
        Actors.Add(Actor);
    }
    UTestRenderNotingThermalSensor* S = NewObject<UTestRenderNotingThermalSensor>(Fx.HostActor, TEXT("BranchChangedOnly"));
    S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S->GetCommonSettings().bExportConfigMetadata = false;
    S->GetCommonSettings().bExportFrameMetadata = false;
    S->ImageWidth = 16;
    S->ImageHeight = 16;
    S->Config.SourceMode = EThermalSourceMode::Material;
    S->Config.MaterialLibrary = Lib;
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    static_cast<UCameraSensorBase*>(S)->InitializeSensor();
    if (!TestTrue(TEXT("precondition: the sensor started under this RHI"), S->IsInitialized())) { return false; }

    struct FSnap
    {
        TArray<FString> Drawn, LeftOut, Keys, Rows, Lines, Members;
        TArray<float> Index;
        uint64 Hash = 0;
    };
    const int32 RowSlot = GetDefault<URsThermalBranchSettings>()->RowSlot;
    auto Take = [RowSlot](UThermalSensor* T)
    {
        FSnap Out;
        for (const TWeakObjectPtr<UPrimitiveComponent>& W : T->BranchDrawn) { Out.Drawn.Add(GetPathNameSafe(W.Get())); }
        for (const auto& E : T->BranchLeftOutList) { Out.LeftOut.Add(E.Object + TEXT("|") + E.Material + TEXT("|") + E.Reason); }
        for (const auto& Pair : T->BranchStates)
        {
            const UPrimitiveComponent* P = Pair.Value.Prim.Get();
            Out.Keys.Add(GetPathNameSafe(P) + TEXT("=") + Pair.Value.Key);
            const TArray<float>& Data = P ? P->GetCustomPrimitiveData().Data : TArray<float>();
            Out.Rows.Add(FString::Printf(TEXT("%s=%g"), *GetPathNameSafe(P), Data.IsValidIndex(RowSlot) ? Data[RowSlot] : 0.0f));
        }
        for (const auto& Pair : T->BranchLineOf) { Out.Lines.Add(FString::Printf(TEXT("%s=%d"), *GetPathNameSafe(Pair.Key.ResolveObjectPtr()), Pair.Value)); }
        for (const auto& Pair : T->MemberComponentsThisWalk)
        {
            Out.Members.Add(FString::Printf(TEXT("%s/%s=%d"), *Pair.Key.Actor.ToString(), *Pair.Key.Name.ToString(), Pair.Value));
        }
        for (TArray<FString>* A : { &Out.Drawn, &Out.LeftOut, &Out.Keys, &Out.Rows, &Out.Lines, &Out.Members }) { A->Sort(); }
        Out.Index = T->BranchIndexTexels;
        Out.Hash = T->BranchSceneHash;
        return Out;
    };
    TArray<UThermalSensor*> Sensors = { S };   // a second one joins later
    auto Picture = [&Sensors, &Fx]()
    {
        for (UThermalSensor* T : Sensors)
        {
            T->NoteBranchSceneChanges(*Fx.World);
            T->RefreshMaterialClasses();
            T->ResolveStaleBranchRows(*Fx.World);
            T->UpdateBranchWorldRows(*Fx.World);
        }
    };
    // Each sensor's index picture as its next capture draws with it: a sensor's rows can move when a later sensor of the
    // same capture hands in its view, and each sensor rebuilds its index picture at its own capture, before it draws.
    auto Settle = [&Sensors, &Fx]()
    {
        for (UThermalSensor* T : Sensors) { T->UpdateBranchWorldRows(*Fx.World); }
    };
    auto Same = [this](const FString& Step, const FSnap& A, const FSnap& B)
    {
        auto Join = [](const TArray<FString>& L) { return FString::Join(L, TEXT(", ")); };
        TestEqual(FString::Printf(TEXT("%s: the drawn list"), *Step), Join(A.Drawn), Join(B.Drawn));
        TestEqual(FString::Printf(TEXT("%s: the left-out list"), *Step), Join(A.LeftOut), Join(B.LeftOut));
        TestEqual(FString::Printf(TEXT("%s: each component's key"), *Step), Join(A.Keys), Join(B.Keys));
        TestEqual(FString::Printf(TEXT("%s: each component's row"), *Step), Join(A.Rows), Join(B.Rows));
        TestEqual(FString::Printf(TEXT("%s: the lines"), *Step), Join(A.Lines), Join(B.Lines));
        TestEqual(FString::Printf(TEXT("%s: the member counts"), *Step), Join(A.Members), Join(B.Members));
        TestTrue(FString::Printf(TEXT("%s: the index picture"), *Step), A.Index == B.Index);
        TestEqual(FString::Printf(TEXT("%s: the world's hash"), *Step), A.Hash, B.Hash);
    };
    // One step: the change, the capture's check (which must ask for the walk Want names: the changed actors alone, none,
    // or every actor), the capture, then a walk of every actor by every sensor, and the two compared per sensor.
    enum class EWalk { Changed, None, Every };
    auto StepWith = [&](const TCHAR* Name, const EWalk Want, TFunctionRef<void()> Change)
    {
        Change();
        for (UThermalSensor* T : Sensors)
        {
            const FString Who = FString::Printf(TEXT("%s (%s)"), Name, *T->GetName());
            T->NoteBranchSceneChanges(*Fx.World);
            TestEqual(FString::Printf(TEXT("%s: a walk of every actor"), *Who), T->bBranchRowsDirty, Want == EWalk::Every);
            if (Want != EWalk::Every)
            {
                TestEqual(FString::Printf(TEXT("%s: some actor to walk"), *Who), T->BranchTouchedActors.Num() > 0, Want == EWalk::Changed);
            }
        }
        Picture();
        Settle();
        TArray<FSnap> Partial;
        for (UThermalSensor* T : Sensors)
        {
            const FString Who = FString::Printf(TEXT("%s (%s)"), Name, *T->GetName());
            TestTrue(FString::Printf(TEXT("%s: the world is as resolved"), *Who), T->BranchRowsMatchWorld(*Fx.World));
            TestEqual(FString::Printf(TEXT("%s: the kept hash is the world's"), *Who), T->BranchSceneHash,
                      UThermalSensor::SceneComponentsHash(*Fx.World));
            Partial.Add(Take(T));
        }
        for (UThermalSensor* T : Sensors) { T->bBranchRowsDirty = true; }
        Picture();
        Settle();
        for (int32 i = 0; i < Sensors.Num(); ++i)
        {
            Same(FString::Printf(TEXT("%s (%s)"), Name, *Sensors[i]->GetName()), Partial[i], Take(Sensors[i]));
        }
    };
    auto Step = [&](const TCHAR* Name, TFunctionRef<void()> Change) { StepWith(Name, EWalk::Changed, Change); };

    AddExpectedMessagePlain(TEXT("left out of the thermal picture"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 0);
    S->bBranchRowsDirty = true;
    Picture();
    TestTrue(TEXT("precondition: a key for a tagged actor"), S->BranchStates.Num() > 0 && Take(S).Keys.ContainsByPredicate(
        [](const FString& K) { return !K.EndsWith(TEXT("=")); }));
    Step(TEXT("an untagged actor spawned, found by the check"), [&]()
    {
        AActor* A = Fx.World->SpawnActor<AActor>();
        AddCube(A, Switched);
        AddCube(A, Other);
    });
    Step(TEXT("a tagged actor spawned and rescanned"), [&]()
    {
        AActor* A = Fx.World->SpawnActor<AActor>();
        A->Tags.Add(FName(TEXT("RS_Thermal=77")));
        AddCube(A, Switched);
        S->RescanActor(A);
        Actors.Add(A);
    });
    Step(TEXT("a mesh attached to a tagged actor"), [&]() { AddCube(Actors[2], Other); });
    Step(TEXT("a material with no switch put on a cube"), [&]()
    {
        TInlineComponentArray<UStaticMeshComponent*> Cubes(Actors[1]);
        Cubes[0]->SetMaterial(0, Plain);
    });
    Step(TEXT("a mesh replaced"), [&]()
    {
        TInlineComponentArray<UStaticMeshComponent*> Cubes(Actors[3]);
        Cubes[0]->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere")));
    });
    Step(TEXT("a tagged actor's cube hidden"), [&]()
    {
        TInlineComponentArray<UStaticMeshComponent*> Cubes(Actors[0]);
        Cubes[0]->SetVisibility(false);
    });
    Step(TEXT("... and shown again"), [&]()
    {
        TInlineComponentArray<UStaticMeshComponent*> Cubes(Actors[0]);
        Cubes[0]->SetVisibility(true);
    });
    Step(TEXT("an actor hidden, as a pool of cars does"), [&]() { Actors[2]->SetActorHiddenInGame(true); });
    Step(TEXT("... and shown again"), [&]() { Actors[2]->SetActorHiddenInGame(false); });
    StepWith(TEXT("a tagged actor moved (its rows do not change)"), EWalk::None, [&]()
    {
        Actors[2]->SetActorLocation(FVector(3000.0, 0.0, 0.0));
    });
    Step(TEXT("a tagged actor removed"), [&]()
    {
        S->OnActorRemoved(Actors[4]);
        Actors[4]->Destroy();
    });
    Step(TEXT("a component destroyed"), [&]()
    {
        TInlineComponentArray<UStaticMeshComponent*> Cubes(Actors[5]);
        Cubes[1]->DestroyComponent();
    });
    Step(TEXT("several changes between two pictures"), [&]()
    {
        AActor* A = Fx.World->SpawnActor<AActor>();
        AddCube(A, Other);
        TInlineComponentArray<UStaticMeshComponent*> Cubes(Actors[1]);
        Cubes[0]->SetMaterial(0, Switched);
        TInlineComponentArray<UStaticMeshComponent*> More(Actors[3]);
        More[1]->SetVisibility(false);
    });
    StepWith(TEXT("a setting of the sensor changed"), EWalk::Every, [&]()
    {
        S->Config.UntaggedFallback = EUntaggedFallback::Hide;
    });
    StepWith(TEXT("the setting put back"), EWalk::Every, [&]()
    {
        S->Config.UntaggedFallback = EUntaggedFallback::Ambient;
    });
    // A level streamed in and out (its handlers, as the world calls them): its actors are walked, no others.
    ULevel* const Level = NewObject<ULevel>(Fx.World);
    TArray<AActor*> Streamed;
    Step(TEXT("a level streamed in"), [&]()
    {
        for (int32 i = 0; i < 3; ++i)
        {
            AActor* A = Fx.World->SpawnActor<AActor>();
            A->Tags.Add(FName(*FString::Printf(TEXT("RS_Thermal=%d"), 60 + i)));
            AddCube(A, Switched);
            Streamed.Add(A);
        }
        for (AActor* A : Streamed) { Level->Actors.Add(A); }
        for (UThermalSensor* T : Sensors) { T->HandleLevelAdded(Level, Fx.World); }
        TestEqual(TEXT("a level streamed in: its actors alone"), S->BranchTouchedActors.Num(), Streamed.Num());
    });
    Step(TEXT("the level streamed out"), [&]()
    {
        for (AActor* A : Streamed) { A->Destroy(); }
        for (UThermalSensor* T : Sensors) { T->HandleLevelRemoved(Level, Fx.World); }
    });
    Step(TEXT("70 actors spawned at once"), [&]()
    {
        for (int32 i = 0; i < 70; ++i) { AddCube(Fx.World->SpawnActor<AActor>(), Switched); }
    });
    // Labels: a mesh with no value set of its own takes its class's, so a label given, changed or taken away changes its row.
    // The sensor is not told: the world's labels say whose changed.
    USensorWorldSubsystem* const Labels = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    AActor* const Labelled = Fx.World->SpawnActor<AActor>();
    AddCube(Labelled, Other);
    StepWith(TEXT("classes with values of their own"), EWalk::Every, [&]()
    {
        S->Config.UntaggedFallback = EUntaggedFallback::StencilClass;
        for (const uint8 Class : { 7, 9 })
        {
            S->ClassFallbackMIDs.Add(Class, UMaterialInstanceDynamic::Create(S->Config.ThermalPassMaterial, S));
        }
    });
    auto KeyOfLabelled = [S, Labelled]()
    {
        const auto* const State = S->BranchStates.Find(TObjectKey<UPrimitiveComponent>(Labelled->FindComponentByClass<UStaticMeshComponent>()));
        return State ? State->Key : FString();
    };
    TArray<FString> KeysSeen = { KeyOfLabelled() };
    for (const TCHAR* const Tag : { TEXT("RS_Seg=7"), TEXT("RS_Seg=9"), TEXT("") })
    {
        Step(*FString::Printf(TEXT("the label '%s'"), Tag), [&]()
        {
            Labelled->Tags.Reset();
            if (*Tag) { Labelled->Tags.Add(Tag); }
            Labels->NotifyActorMutated(Labelled);
        });
        KeysSeen.Add(KeyOfLabelled());
    }
    TestTrue(FString::Printf(TEXT("each label gives the mesh another key, none its first again (%s)"), *FString::Join(KeysSeen, TEXT(" / "))),
             KeysSeen[1] != KeysSeen[0] && KeysSeen[2] != KeysSeen[1] && KeysSeen[2] != KeysSeen[0] && KeysSeen[3] == KeysSeen[0]);
    // Every line of values taken: an actor that comes then finds none, and is given one when lines are free again.
    {
        UMaterialInstanceDynamic* const Filler = UMaterialInstanceDynamic::Create(S->Config.ThermalPassMaterial, S);
        const TObjectKey<UMaterialInstanceDynamic> FillerKey(Filler);
        for (const int32 Line : S->BranchFreeLines) { S->BranchLineKeys[Line - 1] = FillerKey; }
        S->BranchFreeLines.Reset();
        while (1 + S->BranchLineMIDs.Num() < RS::Thermal::Branch::FirstMirrorLine)
        {
            S->BranchLineMIDs.Add(Filler);
            S->BranchLineKeys.Add(FillerKey);
        }
        AActor* const Late = Fx.World->SpawnActor<AActor>();
        Late->Tags.Add(FName(TEXT("RS_Thermal=88")));
        const TObjectKey<UPrimitiveComponent> LateKey(AddCube(Late, Other));   // no library type, so its tag's own value set
        S->RescanActor(Late);
        AddExpectedMessagePlain(TEXT("found none left"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
        Picture();   // at its end the filler's lines are free: no key reads them
        TestTrue(TEXT("with no line left it draws its kind's values"), S->BranchStates.FindChecked(LateKey).Key.IsEmpty());
        Picture();
        TestFalse(TEXT("the next picture gives it a line of its own"), S->BranchStates.FindChecked(LateKey).Key.IsEmpty());
        TestTrue(TEXT("... and asks for no more"), S->BranchRowsMatchWorld(*Fx.World));
    }
    // Two sensors of the world: each walks the changed actors alone, and each equals its walk of every actor.
    UTestRenderNotingThermalSensor* S2 = NewObject<UTestRenderNotingThermalSensor>(Fx.HostActor, TEXT("BranchChangedOnlyTwo"));
    S2->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    S2->GetCommonSettings().bExportConfigMetadata = false;
    S2->GetCommonSettings().bExportFrameMetadata = false;
    S2->ImageWidth = 16;
    S2->ImageHeight = 16;
    S2->Config.SourceMode = EThermalSourceMode::Material;
    S2->Config.MaterialLibrary = Lib;
    Fx.HostActor->AddInstanceComponent(S2);
    S2->RegisterComponent();
    static_cast<UCameraSensorBase*>(S2)->InitializeSensor();
    Sensors.Add(S2);
    Picture();
    Step(TEXT("two sensors: an actor spawned"), [&]() { AddCube(Fx.World->SpawnActor<AActor>(), Other); });
    Step(TEXT("two sensors: a material replaced"), [&]()
    {
        TInlineComponentArray<UStaticMeshComponent*> Cubes(Actors[2]);
        Cubes[0]->SetMaterial(0, Other);
    });
    S2->LeaveBranchWorld();
    S->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchLeftOutListTest,
    "RealisticSensors.Thermal.BranchMode.LeftOutList",
    TestFlags)
bool FRSThermalBranchLeftOutListTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!TestNotNull(TEXT("precondition: the world's API subsystem"), Api)) { return false; }
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor, TEXT("BranchListed"));
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    UThermalSensor* Other = NewObject<UThermalSensor>(Fx.HostActor, TEXT("StencilModeNotListed"));
    Other->Config.SourceMode = EThermalSourceMode::Stencil;
    Fx.HostActor->AddInstanceComponent(Other);
    Other->RegisterComponent();
    UStaticMeshComponent* Plain = AddCube(Fx.World->SpawnActor<AActor>(), nullptr);   // no switch
    UStaticMeshComponent* Smoke = AddCube(Fx.World->SpawnActor<AActor>(),
                                          MakeSwitchedMaterial(TEXT("RsBranchTestListedSmoke"), BLEND_Additive));
    AddExpectedMessagePlain(TEXT("1 component(s) left out of the thermal picture"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    Sensor->ResolveBranchRows(*Fx.World);

    int32 Code = 0;
    FString Message;
    const TSharedPtr<FJsonObject> Root = Api->InvokeMethod(TEXT("get_thermal_left_out"), nullptr, Code, Message);
    if (!TestTrue(FString::Printf(TEXT("get_thermal_left_out answers (%d %s)"), Code, *Message), Root.IsValid())) { return false; }
    const TArray<TSharedPtr<FJsonValue>>* Sensors = nullptr;
    if (!TestTrue(TEXT("with a sensors list"), Root->TryGetArrayField(TEXT("sensors"), Sensors))) { return false; }
    const FString Me = FString::Printf(TEXT("%s.%s"), *GetNameSafe(Fx.HostActor), *Sensor->GetName());
    const FString NotMe = FString::Printf(TEXT("%s.%s"), *GetNameSafe(Fx.HostActor), *Other->GetName());
    const TSharedPtr<FJsonObject>* Mine = nullptr;
    bool bOtherListed = false;
    for (const TSharedPtr<FJsonValue>& V : *Sensors)
    {
        const FString Name = V->AsObject()->GetStringField(TEXT("sensor"));
        if (Name == Me) { Mine = &V->AsObject(); }
        bOtherListed |= Name == NotMe;
    }
    TestFalse(TEXT("a sensor in stencil mode is not listed"), bOtherListed);
    if (!TestNotNull(TEXT("the material-mode sensor is listed"), Mine)) { return false; }
    TestTrue(TEXT("its rows are resolved"), (*Mine)->GetBoolField(TEXT("resolved")));
    // "resolved" is asked when the list is: a material replaced since the resolve, before any capture, says false.
    {
        UMaterial* Replacement = MakeSwitchedMaterial(TEXT("RsBranchTestListedOther"));
        UMaterialInterface* Was = Plain->GetMaterial(0);
        Plain->SetMaterial(0, Replacement);
        int32 Code2 = 0;
        FString Message2;
        const TSharedPtr<FJsonObject> Again = Api->InvokeMethod(TEXT("get_thermal_left_out"), nullptr, Code2, Message2);
        bool bResolved = true;
        for (const TSharedPtr<FJsonValue>& V : Again.IsValid() ? Again->GetArrayField(TEXT("sensors")) : TArray<TSharedPtr<FJsonValue>>())
        {
            if (V->AsObject()->GetStringField(TEXT("sensor")) == Me) { bResolved = V->AsObject()->GetBoolField(TEXT("resolved")); }
        }
        TestFalse(TEXT("a material replaced since the resolve: not resolved, asked before any capture"), bResolved);
        Plain->SetMaterial(0, Was);
    }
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
    Sensor->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchLeavesOutUnfedPinsTest,
    "RealisticSensors.Thermal.BranchMode.LeavesOutUnfedPins",
    TestFlags)
bool FRSThermalBranchLeavesOutUnfedPinsTest::RunTest(const FString& Parameters)
{
    // "Carries the switch" is not the column parameter alone (editor builds): a material whose switched pins are not
    // fed by the switch's outputs of their names draws its own values there in the thermal view. One that has the
    // parameter and no switch call at all, and one whose BaseColor and Emissive are swapped at the switch, are left
    // out and each named once (two resolves); one wired as the scene tool wires it is drawn.
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    UMaterial* Fed = MakeSwitchedMaterial(TEXT("RsBranchTestFed"));
    UMaterial* ColumnOnly = MakeSwitchedMaterial(TEXT("RsBranchTestColumnOnly"), BLEND_Opaque, /*bFeedPins=*/false);
    UMaterial* Swapped = MakeSwitchedMaterial(TEXT("RsBranchTestSwapped"));
    UMaterialExpressionMaterialFunctionCall* Call = SwitchCallOf(*Swapped);
    if (!TestNotNull(TEXT("precondition: the switch call"), Call)) { return false; }
    Swapped->GetEditorOnlyData()->BaseColor.Connect(OutputIndexNamed(*Call, TEXT("Emissive")), Call);
    Swapped->GetEditorOnlyData()->EmissiveColor.Connect(OutputIndexNamed(*Call, TEXT("BaseColor")), Call);
    TestEqual(TEXT("a material wired as the tool wires it: every pin fed"),
              RS::Thermal::Branch::SwitchedPinsNotFedBySwitch(*Fed).Num(), 0);
    TestEqual(TEXT("no switch call: no pin fed"), RS::Thermal::Branch::SwitchedPinsNotFedBySwitch(*ColumnOnly).Num(), 6);
    const TArray<EMaterialProperty> SwappedPins = RS::Thermal::Branch::SwitchedPinsNotFedBySwitch(*Swapped);
    TestTrue(TEXT("two outputs swapped: those two pins are not fed"), SwappedPins.Num() == 2
             && SwappedPins.Contains(MP_BaseColor) && SwappedPins.Contains(MP_EmissiveColor));

    UStaticMeshComponent* FedMesh = AddCube(Fx.World->SpawnActor<AActor>(), Fed);
    UStaticMeshComponent* ColumnOnlyMesh = AddCube(Fx.World->SpawnActor<AActor>(), ColumnOnly);
    UStaticMeshComponent* SwappedMesh = AddCube(Fx.World->SpawnActor<AActor>(), Swapped);
    if (!TestNotNull(TEXT("precondition: the cube mesh loaded"), FedMesh->GetStaticMesh().Get())) { return false; }
    auto LeftOut = [Sensor](const UPrimitiveComponent* C)
    {
        return Sensor->BranchLeftOut.ContainsByPredicate([C](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == C; });
    };
    AddExpectedMessagePlain(TEXT("are not fed by the switch's outputs of their names"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 2);
    AddExpectedMessagePlain(TEXT("2 component(s) left out of the thermal picture"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    Sensor->ResolveBranchRows(*Fx.World);
    Sensor->ResolveBranchRows(*Fx.World);
    TestFalse(TEXT("the fed material's cube is drawn"), LeftOut(FedMesh));
    TestTrue(TEXT("the column-only material's cube is left out"), LeftOut(ColumnOnlyMesh));
    TestTrue(TEXT("the swapped material's cube is left out"), LeftOut(SwappedMesh));
    const bool bNamed = Sensor->BranchLeftOutList.ContainsByPredicate([](const UThermalSensor::FBranchLeftOutEntry& E)
    {
        return E.Material.Contains(TEXT("RsBranchTestSwapped")) && E.Reason.Contains(TEXT("not fed by the thermal switch"));
    });
    TestTrue(TEXT("listed with its material and why"), bNamed);
    Sensor->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchDrawnSlotsOnlyTest,
    "RealisticSensors.Thermal.BranchMode.DrawnSlotsOnly",
    TestFlags)
bool FRSThermalBranchDrawnSlotsOnlyTest::RunTest(const FString& Parameters)
{
    // Only a slot some section draws can reach the thermal picture: a slot no section draws, with no switch or no
    // material at all, does not leave its object out. Every slot is judged when the mesh has no render data (here: a
    // mesh never built). A slot that is drawn and has no material still leaves it out.
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestDrawnSwitched"));
    UMaterial* Plain = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchTestDrawnPlain"), RF_Transient);
    UStaticMesh* OneOfThree = MakeBuiltMesh(/*Drawn*/ 1, /*Slots*/ 3, /*bNanite*/ false);
    if (!TestTrue(TEXT("precondition: the built mesh has render data, one section, three slots"),
                  OneOfThree->GetRenderData() && OneOfThree->GetRenderData()->LODResources.Num() > 0
                  && OneOfThree->GetRenderData()->LODResources[0].Sections.Num() == 1
                  && OneOfThree->GetStaticMaterials().Num() == 3))
    {
        return false;
    }
    auto Place = [&Fx](UStaticMesh* Mesh, UMaterialInterface* A, UMaterialInterface* B, UMaterialInterface* C)
    {
        AActor* Owner = Fx.World->SpawnActor<AActor>();
        UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(Owner);
        Comp->SetStaticMesh(Mesh);
        Comp->SetMaterial(0, A);
        Comp->SetMaterial(1, B);
        Comp->SetMaterial(2, C);
        Owner->AddInstanceComponent(Comp);
        Comp->RegisterComponent();
        return Comp;
    };
    UStaticMeshComponent* SpareUnswitched = Place(OneOfThree, Switched, Plain, nullptr);   // slots 1, 2 drawn by nothing
    UStaticMeshComponent* DrawnUnswitched = Place(OneOfThree, Plain, Switched, Switched);
    // A slot drawn with no material: an override of null on a mesh whose own slot 0 has none.
    UStaticMeshComponent* DrawnEmpty = Place(OneOfThree, nullptr, Switched, Switched);
    UStaticMesh* Unbuilt = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
    for (int32 i = 0; i < 3; ++i) { Unbuilt->GetStaticMaterials().Add(FStaticMaterial(nullptr)); }
    UStaticMeshComponent* NoRenderData = Place(Unbuilt, Switched, Plain, Switched);

    TestEqual(TEXT("the slots a section draws, for the tool"),
              FString::JoinBy(URsThermalBranchPinLibrary::DrawnSlots(SpareUnswitched), TEXT(","), [](int32 i) { return FString::FromInt(i); }),
              FString(TEXT("0")));
    TestEqual(TEXT("every slot when the mesh has no render data"),
              FString::JoinBy(URsThermalBranchPinLibrary::DrawnSlots(NoRenderData), TEXT(","), [](int32 i) { return FString::FromInt(i); }),
              FString(TEXT("0,1,2")));

    AddExpectedMessagePlain(TEXT("3 component(s) left out of the thermal picture"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    Sensor->ResolveBranchRows(*Fx.World);
    auto LeftOut = [Sensor](const UPrimitiveComponent* C)
    {
        return Sensor->BranchLeftOut.ContainsByPredicate([C](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == C; });
    };
    auto Drawn = [Sensor](const UPrimitiveComponent* C)
    {
        return Sensor->BranchDrawn.ContainsByPredicate([C](const TWeakObjectPtr<UPrimitiveComponent>& W) { return W.Get() == C; });
    };
    TestFalse(TEXT("slots no section draws (no switch, no material) do not leave the object out"), LeftOut(SpareUnswitched));
    TestTrue(TEXT("... it is drawn"), Drawn(SpareUnswitched));
    TestTrue(TEXT("a drawn slot with no switch leaves it out"), LeftOut(DrawnUnswitched));
    TestTrue(TEXT("a drawn slot with no material leaves it out"), LeftOut(DrawnEmpty));
    TestTrue(TEXT("with no render data every slot is judged"), LeftOut(NoRenderData));
    Sensor->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchRespawnedUnderItsNameTest,
    "RealisticSensors.Thermal.BranchMode.RespawnedUnderItsName",
    TestFlags)
bool FRSThermalBranchRespawnedUnderItsNameTest::RunTest(const FString& Parameters)
{
    // A host that removes its vehicles after one recording and spawns them again under the same RS_Name for the next: the
    // new ones have the levels, and count in the render set, as the first ones did, for each of two sensors.
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!TestNotNull(TEXT("precondition: the thermal world subsystem"), Subsys)) { return false; }
    UMaterial* Switched = MakeSwitchedMaterial(TEXT("RsBranchTestRespawned"));
    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    FMaterialTypeEntry Steel;
    Steel.TypeName = FName("Steel");
    Lib->Types = { Steel };
    FMaterialBinding Binding;
    Binding.Material = Switched;
    Binding.TypeName = FName("Steel");
    Lib->MaterialBindings = { Binding };

    TArray<UThermalSensor*> Sensors;
    for (const TCHAR* Name : { TEXT("BranchRespawnA"), TEXT("BranchRespawnB") })
    {
        UTestRenderNotingThermalSensor* S = NewObject<UTestRenderNotingThermalSensor>(Fx.HostActor, Name);
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        S->Config.SourceMode = EThermalSourceMode::Material;
        S->Config.MaterialLibrary = Lib;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        static_cast<UCameraSensorBase*>(S)->InitializeSensor();
        if (!TestTrue(TEXT("precondition: the sensor started under this RHI"), S->IsInitialized())) { return false; }
        Sensors.Add(S);
    }
    auto SpawnCars = [&Fx, Switched]()
    {
        TArray<AActor*> Cars;
        for (int32 i = 0; i < 3; ++i)
        {
            AActor* Car = Fx.World->SpawnActor<AActor>();
            Car->Tags.Add(FName(*FString::Printf(TEXT("RS_Name:RespawnTest_%d"), i)));
            AddCube(Car, Switched);
            AddCube(Car, Switched);
            Cars.Add(Car);
        }
        return Cars;
    };
    auto Check = [&](const TCHAR* When, const TArray<AActor*>& Cars)
    {
        for (UThermalSensor* S : Sensors)
        {
            S->NoteBranchSceneChanges(*Fx.World);
            S->ResolveStaleBranchRows(*Fx.World);
        }
        for (const UThermalSensor* S : Sensors)
        {
            const FString Who = FString::Printf(TEXT("%s, %s"), When, *S->GetName());
            TestEqual(FString::Printf(TEXT("%s: the components in the render set"), *Who), S->PendingRenderSetComponentCount, 6);
            TSet<const AActor*> Held;
            for (const TPair<FThermalLevelKey, FThermalMemberMID>& Member : S->MemberMIDs)
            {
                Held.Add(Member.Value.Actor.Get());
                TestNotNull(FString::Printf(TEXT("%s: the level of %s"), *Who, *Member.Key.Actor.ToString()), Subsys->GetLevel(Member.Key));
            }
            for (const AActor* Car : Cars) { TestTrue(FString::Printf(TEXT("%s: %s is a member"), *Who, *Car->GetName()), Held.Contains(Car)); }
        }
    };
    TArray<AActor*> Cars = SpawnCars();
    Check(TEXT("first recording"), Cars);
    for (AActor* Car : Cars) { Car->Destroy(); }
    Cars = SpawnCars();
    Check(TEXT("spawned again"), Cars);

    // The same for one vehicle replaced between two pictures: the walk of the changed actors alone.
    Cars[1]->Destroy();
    AActor* Replaced = Fx.World->SpawnActor<AActor>();
    Replaced->Tags.Add(FName(TEXT("RS_Name:RespawnTest_1")));
    AddCube(Replaced, Switched);
    AddCube(Replaced, Switched);
    Cars[1] = Replaced;
    Check(TEXT("one replaced"), Cars);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchMemberFollowsMoveTest,
    "RealisticSensors.Thermal.BranchMode.MemberFollowsMove",
    TestFlags)
bool FRSThermalBranchMemberFollowsMoveTest::RunTest(const FString& Parameters)
{
    // A member level's probe follows its actor: each capture's FollowBranchMembers re-registers a member whose actor moved more than 1 m
    // since its probe was stamped, and leaves one that did not. Then the cost per picture of a street of driving cars
    // (members that all move every picture), told, not judged.
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!TestNotNull(TEXT("precondition: the thermal world subsystem"), Subsys)) { return false; }
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    if (!TestNotNull(TEXT("precondition: a pass material to mint from"), Sensor->Config.ThermalPassMaterial.Get())) { return false; }
    FMaterialThermal Mat;
    Mat.Emissivity = 0.9f;
    UMaterialInstanceDynamic* PooledMID = Sensor->GetOrCreateInlineMID(Mat);
    if (!TestNotNull(TEXT("precondition: a pooled instance"), PooledMID)) { return false; }
    FThermalPooledSlot Pooled;
    Pooled.Key = RS::Thermal::MakeInlineKey(Mat.LevelHash());
    Pooled.Mat = Mat;
    Pooled.bPooled = true;
    const FVector SunDirToward(0.0, 0.0, 1.0);
    UStaticMesh* Sphere = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
    auto SpawnCar = [&Fx, Sphere](const FVector& At)
    {
        AStaticMeshActor* Car = Fx.World->SpawnActor<AStaticMeshActor>(At, FRotator::ZeroRotator);
        Car->SetMobility(EComponentMobility::Movable);
        Car->GetStaticMeshComponent()->SetStaticMesh(Sphere);
        return Car;
    };
    AStaticMeshActor* Car = SpawnCar(FVector::ZeroVector);
    AStaticMeshActor* Parked = SpawnCar(FVector(0.0, 1000.0, 0.0));
    const bool bMinted = Sensor->EnsureMemberMID(Pooled, Car, PooledMID, SunDirToward, false) != nullptr
                      && Sensor->EnsureMemberMID(Pooled, Parked, PooledMID, SunDirToward, false) != nullptr;
    if (!TestTrue(TEXT("precondition: both members minted (a measurable static mesh)"), bMinted)) { return false; }
    const FThermalLevelKey CarKey = RS::Thermal::MakeMemberKey(Pooled.Key, Car);
    const FThermalLevelKey ParkedKey = RS::Thermal::MakeMemberKey(Pooled.Key, Parked);
    Car->SetActorLocation(FVector(500.0, 0.0, 0.0));        // 5 m: past the 1 m threshold
    Parked->SetActorLocation(FVector(50.0, 1000.0, 0.0));   // 0.5 m: under it
    Sensor->FollowBranchMembers();
    const FThermalLevel* CarLevel = Subsys->GetLevel(CarKey);
    const FThermalLevel* ParkedLevel = Subsys->GetLevel(ParkedKey);
    TestTrue(TEXT("a member moved 5 m: its probe follows it"), CarLevel && CarLevel->EnvProbeLocation.Equals(FVector(500.0, 0.0, 0.0), 1.0));
    TestTrue(TEXT("a member moved 0.5 m keeps its probe"), ParkedLevel && ParkedLevel->EnvProbeLocation.Equals(FVector(0.0, 1000.0, 0.0), 1.0));

    // A street of driving cars: 200 members, each moved 2 m before every picture, among 2,000 other actors.
    for (int32 i = 0; i < 2000; ++i) { Fx.World->SpawnActor<AActor>(); }
    TArray<AStaticMeshActor*> Street;
    for (int32 i = 0; i < 200; ++i)
    {
        AStaticMeshActor* C = SpawnCar(FVector(1000.0 * i, 5000.0, 0.0));
        Sensor->EnsureMemberMID(Pooled, C, PooledMID, SunDirToward, false);
        Street.Add(C);
    }
    TArray<double> Ms;
    for (int32 k = 1; k <= 11; ++k)
    {
        for (AStaticMeshActor* C : Street) { C->AddActorWorldOffset(FVector(200.0, 0.0, 0.0)); }
        const double T0 = FPlatformTime::Seconds();
        Sensor->FollowBranchMembers();
        Ms.Add(1000.0 * (FPlatformTime::Seconds() - T0));
    }
    Ms.Sort();
    const FThermalLevel* Last = Subsys->GetLevel(RS::Thermal::MakeMemberKey(Pooled.Key, Street.Last()));
    TestTrue(TEXT("a driving car's probe is where the car is"), Last && Last->EnvProbeLocation.Equals(Street.Last()->GetActorLocation(), 1.0));
    const FString Told = FString::Printf(TEXT("MemberFollowsMove: 200 members moving 2 m per picture among %d actors: %.3f ms ")
                                         TEXT("median, %.3f ms max per picture (11 pictures)"), 2203, Ms[5], Ms.Last());
    UE_LOG(LogTemp, Display, TEXT("%s"), *Told);
    AddInfo(Told);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchLeftOutWarnedOnceTest,
    "RealisticSensors.Thermal.BranchMode.LeftOutWarnedOnce",
    TestFlags)
bool FRSThermalBranchLeftOutWarnedOnceTest::RunTest(const FString& Parameters)
{
    // Objects that arrive left out one after another (cars of a traffic, each drawing a material with no switch): the
    // left-out Warning is given once, by the first resolve that leaves one out; each later arrival is not a new
    // Warning, only a count in a Log line at most every so often.
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    UMaterial* Plain = NewObject<UMaterial>(GetTransientPackage(), TEXT("RsBranchTestArrivalPlain"), RF_Transient);
    FWarningCounter LeftOutWarnings(TEXT("left out of the thermal picture"));
    for (int32 k = 0; k < 5; ++k)
    {
        AddCube(Fx.World->SpawnActor<AActor>(), Plain);
        Sensor->NoteBranchSceneChanges(*Fx.World);
        Sensor->ResolveStaleBranchRows(*Fx.World);
        const int32 Arrived = Sensor->BranchLeftOutList.FilterByPredicate([Plain](const UThermalSensor::FBranchLeftOutEntry& E)
        {
            return E.Material == Plain->GetPathName();
        }).Num();
        TestEqual(FString::Printf(TEXT("arrival %d: every arrival is on the left-out list"), k + 1), Arrived, k + 1);
    }
    TestEqual(TEXT("one left-out Warning for five arrivals"), LeftOutWarnings.Num(), 1);
    Sensor->LeaveBranchWorld();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTerrainSetTest,
    "RealisticSensors.Thermal.BranchMode.TerrainSharedSet",
    TestFlags)
bool FRSThermalBranchTerrainSetTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    // The sun 70 degrees up: a flat sheet's shape factor is sin(70) = 0.94, far from the isotropic 0.25.
    AActor* SunActor = Fx.World->SpawnActor<AActor>();
    UThermalObjectComponent* Sun = NewObject<UThermalObjectComponent>(SunActor);
    Sun->Shape = EThermalSourceShape::Directional;
    Sun->Temperature_C = 5500.0f;
    Sun->bSkipDynamics = true;
    SunActor->AddInstanceComponent(Sun);
    Sun->RegisterComponent();
    Sun->SetWorldRotation(FRotator(-70.0f, 0.0f, 0.0f));

    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    FMaterialTypeEntry Soil;
    Soil.TypeName = FName(TEXT("Soil"));
    Lib->Types = { Soil };
    Sensor->Config.MaterialLibrary = Lib;
    Sensor->BuildMaterialTypeMIDs();
    const TObjectPtr<UMaterialInstanceDynamic>* Found = Sensor->MaterialTypeMIDs.Find(FName(TEXT("Soil")));
    if (!TestTrue(TEXT("precondition: the type's value set was built"), Found && *Found)) { return false; }
    UMaterialInstanceDynamic* Set = *Found;
    const FThermalLevelKey Key = RS::Thermal::MakeTypeKey(FName(TEXT("Soil")));
    Sensor->PushPerActorEnvironmentToMIDs();   // the capture's push: the set's own PatternMean
    Set->SetScalarParameterValue(TEXT("BaseT_C"), 41.5f);

    UMaterialInstanceDynamic* const Terrain = Sensor->BranchTerrainSet(*Set, Key);
    UMaterialInstanceDynamic* const Again = Sensor->BranchTerrainSet(*Set, Key);
    TestTrue(TEXT("a terrain on a shared set takes a line of its own"), Terrain && Terrain != Set);
    TestTrue(TEXT("two terrains on one set share that line"), Again == Terrain);
    if (!Terrain) { return false; }

    const UThermalWorldSubsystem* Subsys = Fx.World->GetSubsystem<UThermalWorldSubsystem>();
    const float LevelM = Subsys ? Subsys->ComputeLevelSolarShapeFactor(Key) : -1.0f;
    TestTrue(TEXT("precondition: the set's level is solved for a flat sheet in a high sun"),
             FMath::IsNearlyEqual(LevelM, FMath::Sin(FMath::DegreesToRadians(70.0f)), 1.e-3f));
    TestEqual(TEXT("the terrain's line subtracts the m its set's level is solved with"),
              Sensor->BranchLineScalar(*Terrain, TEXT("PatternMean")), LevelM, 1.e-6f);
    TestEqual(TEXT("the terrain's line reads the set's other values"), Sensor->BranchLineScalar(*Terrain, TEXT("BaseT_C")),
              41.5f, 1.e-6f);
    TestEqual(TEXT("the set's own line, a mesh's on that set, subtracts the same m once pushed"),
              Sensor->BranchLineScalar(*Set, TEXT("PatternMean")), LevelM, 1.e-6f);
    // The sun moves: the terrain's line follows at the next table write, the set's at the next push.
    Sun->SetWorldRotation(FRotator(-30.0f, 0.0f, 0.0f));
    TestEqual(TEXT("the terrain's line follows the sun"), Sensor->BranchLineScalar(*Terrain, TEXT("PatternMean")),
              FMath::Sin(FMath::DegreesToRadians(30.0f)), 1.e-3f);
    Sensor->PushPerActorEnvironmentToMIDs();
    TestEqual(TEXT("...and so does the set's own line"), Sensor->BranchLineScalar(*Set, TEXT("PatternMean")),
              Sensor->BranchLineScalar(*Terrain, TEXT("PatternMean")), 1.e-6f);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalBranchTerrainProxyTagTest,
    "RealisticSensors.Thermal.BranchMode.TerrainProxyTag",
    TestFlags)
bool FRSThermalBranchTerrainProxyTagTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Sensor->Config.SourceMode = EThermalSourceMode::Material;
    Sensor->Config.UntaggedFallback = EUntaggedFallback::Ambient;
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();

    ALandscape* Main = Fx.World->SpawnActor<ALandscape>();
    ALandscapeStreamingProxy* Proxy = Fx.World->SpawnActor<ALandscapeStreamingProxy>();
    ALandscapeStreamingProxy* OwnProxy = Fx.World->SpawnActor<ALandscapeStreamingProxy>();
    if (!TestTrue(TEXT("precondition: the landscape actors spawned"), Main && Proxy && OwnProxy)) { return false; }
    Proxy->SetLandscapeActor(Main);
    OwnProxy->SetLandscapeActor(Main);
    if (!TestTrue(TEXT("precondition: the proxy names its main landscape"), Proxy->GetLandscapeActor() == Main))
    {
        return false;
    }
    UMaterialInstanceDynamic* MainSet = UMaterialInstanceDynamic::Create(Sensor->Config.ThermalPassMaterial, Sensor);
    UMaterialInstanceDynamic* OwnSet = UMaterialInstanceDynamic::Create(Sensor->Config.ThermalPassMaterial, Sensor);
    const TMap<TObjectKey<AActor>, UMaterialInstanceDynamic*> Sets = { { TObjectKey<AActor>(Main), MainSet }, { TObjectKey<AActor>(OwnProxy), OwnSet } };

    TOptional<FThermalLevelKey> Shared;
    TestTrue(TEXT("a proxy with no value set of its own takes its main landscape's"),
             Sensor->ResolveTerrainMID(Proxy, nullptr, Sets, Shared) == MainSet);
    TestFalse(TEXT("that value set is the main landscape's own, not a shared one"), Shared.IsSet());
    TestTrue(TEXT("a proxy with a value set of its own keeps it"), Sensor->ResolveTerrainMID(OwnProxy, nullptr, Sets, Shared) == OwnSet);
    TestTrue(TEXT("the main landscape takes its own"), Sensor->ResolveTerrainMID(Main, nullptr, Sets, Shared) == MainSet);
    const AActor* const Namesake = NewObject<AActor>(GetTransientPackage(), Main->GetFName());
    TestTrue(TEXT("an actor of the same name elsewhere (another level) does not"), Sensor->ResolveTerrainMID(Namesake, nullptr, Sets, Shared) != MainSet);
    Sensor->ResolveBranchRows(*Fx.World);
    Sensor->NoteBranchActorChanged(Main);
    TestTrue(TEXT("a change of the main landscape is a change of its proxies"), Sensor->BranchTouchedActors.Num() == 3
             && Sensor->BranchTouchedActors.Contains(TObjectKey<AActor>(Proxy)));

    // A main landscape whose level has streamed out lives on without a world until the next garbage collection.
    ULevel* const GoneLevel = NewObject<ULevel>(NewObject<UWorld>(GetTransientPackage()));
    ALandscape* const Gone = NewObject<ALandscape>(GoneLevel);
    Proxy->SetLandscapeActor(Gone);
    if (!TestTrue(TEXT("precondition: a main landscape with no world"), Proxy->GetLandscapeActor() == Gone && !Gone->GetWorld())) { return false; }
    Sensor->BranchTouchedActors.Reset();
    Sensor->NoteBranchActorChanged(Gone);
    TestTrue(TEXT("its going is a change of the proxy that stays"), Sensor->BranchTouchedActors.Contains(TObjectKey<AActor>(Proxy)));
    const TMap<TObjectKey<AActor>, UMaterialInstanceDynamic*> GoneSets = { { TObjectKey<AActor>(Gone), MainSet } };
    TestTrue(TEXT("... which takes its values no longer"), Sensor->ResolveTerrainMID(Proxy, nullptr, GoneSets, Shared) != MainSet);
    Proxy->SetLandscapeActor(Main);
    Sensor->LeaveBranchWorld();
    const TMap<TObjectKey<AActor>, UMaterialInstanceDynamic*> None;
    Sensor->ResolveTerrainMID(Proxy, nullptr, None, Shared);
    TestTrue(TEXT("with no value set anywhere, the general (shared) values"),
             Shared.IsSet() && Shared.GetValue() == RS::Thermal::MakeAmbientKey());
    return true;
}


#endif
