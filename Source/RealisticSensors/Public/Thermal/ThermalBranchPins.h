// ThermalBranchPins.h — the root pins a switched material feeds from MF_SensorSwitch, and the flag that makes such a
// pin draw a constant instead of the switch (editor builds only: the flag lives in a material's editor-only data).
//
// Each root pin of a material (FColorMaterialInput, FScalarMaterialInput) carries a "use constant" flag beside its
// wire. With the flag set the engine compiles the pin's constant and IGNORES the wire (MaterialShared.cpp,
// FColorMaterialInput::CompileWithDefault and FScalarMaterialInput::CompileWithDefault). The material editor sets the
// flag on every unconnected pin when a material is applied or saved there (MaterialGraph.cpp,
// UMaterialGraph::LinkMaterialExpressionsFromGraph, through UMaterialGraphNode_Root::UpdateInputUseConstant), and
// connecting a pin from editor Python (UMaterialEditingLibrary::ConnectMaterialProperty) leaves it as it was. So a pin
// the scene tool wires to the switch can still compile the constant it had while unconnected: Specular 0.5 and
// Emissive 0 then draw, in the thermal view, 0.018 on every channel, which decodes as a plausible wrong number. The
// flag is a plain bit-field, out of reach of editor Python, so the scene tool clears and checks it through the
// library below.
#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "SceneTypes.h"   // EMaterialProperty
#include "ThermalBranchPins.generated.h"

class UMaterial;
class UMaterialInstanceConstant;
class UMaterialInterface;
class UMaterialParameterCollection;
class UMaterialExpression;
class UMaterialFunction;
class ALandscapeProxy;
class UActorComponent;
class UWorld;
class UMeshComponent;
struct FExpressionInput;

namespace RS::Thermal::Branch
{
    /**
     * The material slots some section of a mesh component draws: every section of every level of detail of its mesh
     * (a Nanite mesh draws the sections of its first level), through a skinned mesh's per-level material map
     * (LODMaterialMap). A slot no section draws is never drawn, so its material cannot reach the thermal picture.
     * A section hidden at run time counts as drawn: it can be shown again with nothing told.
     * @param Mesh      The component.
     * @param OutDrawn  Set to one bit per slot (GetNumMaterials), true for a slot some section draws.
     * @return False when it cannot tell (no mesh, no render data yet, a mesh still compiling, a component of a kind
     *         whose sections it does not read): then every slot counts as drawn, and OutDrawn is all true.
     */
    REALISTICSENSORS_API bool DrawnSlots(const UMeshComponent& Mesh, TBitArray<>& OutDrawn);

#if WITH_EDITORONLY_DATA
    /** The root pins the scene tool feeds from MF_SensorSwitch.
     *  @return BaseColor, Metallic, Specular, Roughness, EmissiveColor and Opacity. */
    REALISTICSENSORS_API TConstArrayView<EMaterialProperty> SwitchedPins();

    /**
     * The switched pins of a material that are wired and still compile their constant (the flag set). A material
     * that uses material attributes writes through its one attributes pin and leaves these pins unused: none.
     * @param Material  The base material.
     * @return Those pins, in SwitchedPins order; empty when every wired switched pin compiles its wire.
     */
    REALISTICSENSORS_API TArray<EMaterialProperty> SwitchedPinsDrawingTheirConstant(const UMaterial& Material);

    /**
     * Clear the flag on every wired switched pin that has it, so the pin compiles its wire. The material is not
     * recompiled or saved here: the caller does both.
     * @param Material  The base material.
     * @return The pins cleared, in SwitchedPins order.
     */
    REALISTICSENSORS_API TArray<EMaterialProperty> ClearConstantOnSwitchedPins(UMaterial& Material);

    /**
     * The value somebody typed on a switched pin in the material editor, which the engine draws where nothing is wired to
     * the pin. The engine keeps it when the pin is wired later, so it is still there in a material the scene tool edited.
     * @param Material  The base material.
     * @param Pin       The pin.
     * @param OutValue  The value (a scalar in R); untouched when there is none.
     * @return False when nobody typed one: the pin has the engine's own default, draws no constant (unwired, without the
     *         flag), is no switched pin, or the material uses material attributes.
     */
    REALISTICSENSORS_API bool TypedPinValue(const UMaterial& Material, EMaterialProperty Pin, FLinearColor& OutValue);

    /** A pin's name as the material editor shows it ("BaseColor", "EmissiveColor").
     *  @param Pin  The pin.
     *  @return Its name. */
    REALISTICSENSORS_API FString PinName(EMaterialProperty Pin);

    /**
     * Whether the material's Opacity reaches the thermal view through something other than MF_SensorSwitch: its
     * Opacity pin (or its Make Material Attributes node's Opacity input) is wired, and not to the switch; or its
     * attributes come from any other node (a function call, a blend) with no Set Material Attributes node after it
     * whose Opacity the switch feeds. A see-through slot on such a material would mix its thermal pixel with what is
     * behind it in the thermal view, which the encoding does not survive (a material the scene tool edited before the
     * switch carried Opacity).
     * @param Material  The base material.
     * @return True when the Opacity is wired past the switch; false when it is fed by the switch or not wired (1).
     */
    REALISTICSENSORS_API bool OpacityBypassesSwitch(const UMaterial& Material);

    /**
     * The first value of a collection that a material's graph reads directly, not through MF_ThermalScene: its own
     * graph and every function it calls, at any depth (MF_ThermalScene itself excepted). Material mode accepts a
     * landscape only when its thermal look reads every value of MPC_ThermalScene through MF_ThermalScene (the table's
     * scene line): the collection is not written for one capture's view, so a direct read would draw another view's
     * values.
     * @param Material    The base material.
     * @param Collection  The collection (MPC_ThermalScene); null gives none.
     * @return That value's name; empty when every read of the collection goes through MF_ThermalScene.
     */
    REALISTICSENSORS_API FString DirectCollectionRead(const UMaterial& Material, const UMaterialParameterCollection* Collection);

    /**
     * Whether an expression is a call of the plugin's MF_SensorSwitch.
     * @param Expression  The expression; null is none.
     * @return True for a call of the switch.
     */
    REALISTICSENSORS_API bool IsSwitchCall(const UMaterialExpression* Expression);

    /**
     * The switched pins whose value does not come from MF_SensorSwitch's output of the same name (Emissive for
     * EmissiveColor): the material's own pins, or, for a material that uses material attributes, its Make Material
     * Attributes node's inputs or its Set Material Attributes node's attributes (a Set node must also pass the
     * material's own attributes on, through its first input). A pin fed by another of the switch's outputs (two pins
     * swapped) is one of them.
     * @param Material  The base material.
     * @return Those pins, in SwitchedPins order; empty when the switch feeds every one.
     */
    REALISTICSENSORS_API TArray<EMaterialProperty> SwitchedPinsNotFedBySwitch(const UMaterial& Material);

    /**
     * Whether an expression is a call of the plugin's MF_ThermalSide, whose Flag output is 1 in the thermal view.
     * @param Expression  The expression; null is none.
     * @return True for a call of the side.
     */
    REALISTICSENSORS_API bool IsSideCall(const UMaterialExpression* Expression);

    /**
     * What feeds one own input of a material's MF_SensorSwitch call.
     * @param Material   The base material.
     * @param InputName  The input's name ("OwnBaseColor").
     * @return The input, wired; null when the material has no such call or nothing is wired to it.
     */
    const FExpressionInput* SwitchInputOf(const UMaterial& Material, const TCHAR* InputName);

    /**
     * Whether a material's MF_ThermalSide call takes the material's own BaseColor (its OwnBaseColor input is wired), for
     * the sun each pixel takes up by its colour (RS ADR-0058). A material the scene tool edited before that input was
     * there does not, and draws one absorptivity.
     * @param Material  The base material.
     * @return True when it has such a call, wired.
     */
    REALISTICSENSORS_API bool SideTakesOwnColour(const UMaterial& Material);

    /**
     * Whether a material's MF_ThermalSide call takes the material's own Roughness (its OwnRoughness input is wired), for how
     * far a surface mirrors (RS ADR-0060). A material the scene tool edited before that input was there does not, and
     * mirrors nothing.
     * @param Material  The base material.
     * @return True when it has such a call, wired.
     */
    REALISTICSENSORS_API bool SideTakesOwnRoughness(const UMaterial& Material);

    /**
     * The mean linear luminance (Rec. 709 weights) of a baked colour picture over the texels a cut-out leaves.
     * @param Colours    The colour picture.
     * @param bLinear    Whether it is stored linear; else sRGB.
     * @param CutOut     The Opacity Mask picture of the same size (red, stored linear); empty when nothing is cut.
     * @param ClipValue  A texel whose mask is below this is cut away and does not count.
     * @return The mean, 0..1; -1 when no texel is left.
     */
    REALISTICSENSORS_API float MeanVisibleLuminance(TConstArrayView<FColor> Colours, bool bLinear,
                                                    TConstArrayView<FColor> CutOut, float ClipValue);

    /**
     * Whether a coloured-transmittance material (thin glass: a thin translucent shading model, which the engine draws
     * with the blend mode BLEND_TranslucentColoredTransmittance under Substrate) lets what is behind it through in the
     * thermal view. Its Opacity 1 is not enough there: the background is scaled by its transmittance colour and its
     * surface coverage. It is routed when its Thin Translucent Material Output's TransmittanceColor and SurfaceCoverage
     * come from a Lerp whose Alpha is MF_ThermalSide's Flag and whose B is 0 (the colour) and 1 (the coverage)
     * (URsThermalBranchPinLibrary::WireThinTranslucentThroughSwitch): in the thermal view the glass is then solid, as
     * glass is to a thermal camera; in every other view it is as before. A material built on Substrate nodes (its
     * front material wired) has a transmittance of its own graph's: never routed.
     * @param Material  The base material.
     * @return True when the material has no such output, or one not routed, or a Substrate front material.
     */
    REALISTICSENSORS_API bool ThinTranslucentBypassesSwitch(const UMaterial& Material);
#endif
}

/** What became of measuring a material's mean colour (URsThermalBranchPinLibrary::MeanOwnColour). */
UENUM(BlueprintType)
enum class ERsColourMeasure : uint8
{
    /** The mean was measured. */
    Measured,
    /** The material's colour cannot be measured: it depends on the surface it is on, or its cut-out leaves nothing. */
    NotMeasurable,
    /** The measuring did not work here; nothing is known of the material. */
    Failed,
};

/** The scene tool's door to what editor Python cannot reach (Content/Python/thermal_scene_prepare.py): the switched
 *  pins' "use constant" flag, a material's compile errors once its shaders have finished compiling, an
 *  instance's opacity mask clip value override, and a material's mean colour. */
UCLASS()
class REALISTICSENSORS_API URsThermalBranchPinLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
#if WITH_EDITOR
    /**
     * The switched pins of Material that are wired and still compile their constant (see the file comment).
     * @param Material  The base material; none gives none.
     * @return Their names ("Specular", "EmissiveColor"); empty when the switch reaches every pin.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static TArray<FString> SwitchedPinsDrawingTheirConstant(UMaterial* Material);

    /**
     * Clear the flag on every wired switched pin of Material that has it. Recompile and save the material after.
     * @param Material  The base material; none clears nothing.
     * @return The names of the pins cleared.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static TArray<FString> ClearConstantOnSwitchedPins(UMaterial* Material);

    /**
     * The value somebody typed on one of Material's switched pins (RS::Thermal::Branch::TypedPinValue).
     * @param Material  The base material; none has none.
     * @param Pin       The pin.
     * @param OutValue  The value (a scalar in R); black when there is none.
     * @return True when there is one.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static bool TypedPinValue(UMaterial* Material, EMaterialProperty Pin, FLinearColor& OutValue);

    /**
     * The compile errors of Material for the shader platform this editor runs, read after its shaders have FINISHED
     * compiling (it waits for them, as UMaterialEditingLibrary::GetStatistics does), so the answer does not hang on
     * whether the compile that came before it ran to its end. A material that does not compile draws the engine's
     * default material, silently in a game.
     * @param Material  The material, or an instance (which compiles for itself when its static switches or overrides
     *                  differ); none gives one error.
     * @return The errors; empty when it compiled.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static TArray<FString> CompileErrorsWhenCompiled(UMaterialInterface* Material);

    /**
     * How many textures the graph of a material or an instance binds, as last translated; a virtual one counts as two. The
     * engine's own (scene textures, reflections, the shadows of a see-through surface) come on top in some passes, so it
     * ranks materials; what is past the 64 a shader takes, the compiler says (CompileErrorsWhenCompiled).
     * @param Material  The material or the instance.
     * @return The count; 0 when it has not been translated.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static int32 NumTexturesBound(UMaterialInterface* Material);

    /**
     * Give Instance an opacity mask clip value of its own (an override, which editor Python cannot reach: the
     * overrides' struct is not exposed to it), and update its static permutation. Save it after.
     * @param Instance  The instance; none changes nothing.
     * @param Value     The clip value.
     * @return True when it changed; false when it carried that override already.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static bool SetOpacityMaskClipOverride(UMaterialInstanceConstant* Instance, float Value);

    /**
     * Set a scalar parameter of an instance as UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue does, without
     * making every render state of the level again: that call does so for each value (it updates the static permutation, which a
     * number is no part of), which on a level of many thousand meshes takes a second a value and fills the engine's queues until
     * it stops. The instances below it that have no value of their own show the new one too. Does nothing, with a Warning, while a
     * game runs. Save the instance after.
     * @param Instance  The instance; none changes nothing.
     * @param Name      The parameter.
     * @param Value     Its value.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static void SetInstanceScalar(UMaterialInstanceConstant* Instance, FName Name, float Value);

    /**
     * Collect garbage now, not at the next tick as SystemLibrary.collect_garbage does: a script that runs for an hour gives the
     * engine no tick. Its handles and the texture streamer's queue, which it empties after a collection, would run out. Does
     * nothing, with a Warning, while a game runs.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static void CollectGarbageNow();

    /**
     * Take one expression out of a material function's graph, as UMaterialEditingLibrary::DeleteMaterialExpressionInFunction
     * does, also for a function the engine keeps rooted (one a class default object loaded at start, as the thermal
     * pass material's functions): the engine's call asserts there, marking a rooted object as garbage. The expression
     * leaves the graph and the package; it is marked garbage only when it is not rooted. Wires into it are not
     * touched: rewire them first. Save the function after.
     * @param Function    The function; none changes nothing.
     * @param Expression  An expression of its graph; another changes nothing.
     * @return True when it was taken out.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static bool DeleteExpressionInFunction(UMaterialFunction* Function, UMaterialExpression* Expression);

    /**
     * Put MF_SensorSwitch between a material-attributes material's attributes and its one attributes pin, whatever
     * feeds that pin (a function call, a blend, a layer stack): the source's BaseColor, Metallic, Specular, Roughness,
     * EmissiveColor and Opacity, read by Break, into the switch's Own inputs; the source itself into Set's first input,
     * so every other attribute (normal, cut-out, vertex and depth offsets, custom ones) passes on untouched; the
     * switch's six outputs into Set's attributes of those names (added to it); Set into the attributes pin. Editor
     * Python cannot add a Set node's attributes. Recompile and save the material after.
     * @param Material  The base material; it must use material attributes, with something wired to them.
     * @param Break     A Break Material Attributes node of its graph, unwired.
     * @param Switch    Its MF_SensorSwitch call, its Own inputs unwired.
     * @param Set       A Set Material Attributes node of its graph, unwired.
     * @return Empty when wired; else why not (nothing is changed then, but for wires made before the failure).
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static FString WireSwitchAroundAttributes(UMaterial* Material, UMaterialExpression* Break, UMaterialExpression* Switch,
                                              UMaterialExpression* Set);

    /**
     * The switched pins of Material whose value does not come from MF_SensorSwitch (see
     * RS::Thermal::Branch::SwitchedPinsNotFedBySwitch).
     * @param Material  The base material; none gives every pin.
     * @return Their names ("BaseColor", "EmissiveColor"); empty when the switch feeds every one.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static TArray<FString> SwitchedPinsNotFedBySwitch(UMaterial* Material);

    /**
     * How many of a landscape's grass maps are outdated now (ALandscapeProxy::GetOutdatedGrassMapCount, which editor
     * Python cannot reach). An editor save of the package that holds the landscape builds its outdated grass maps, so
     * the grass every camera sees can change although nothing else did: the scene tool says so when it saves one.
     * @param Landscape  The landscape (or one of its proxies); none gives 0.
     * @return The outdated grass maps; 0 for a landscape without grass.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static int32 OutdatedGrassMaps(ALandscapeProxy* Landscape);

    /**
     * How a component was made (UActorComponent::CreationMethod, which editor Python cannot read), which says whether a
     * material slot the scene tool sets on it in a level is kept: one added to the placed actor ("instance"), made by
     * the actor's C++ class ("native") or by its blueprint's component list ("blueprint") is saved with the actor, the
     * slot with it; one made by the actor's construction script ("construction script") is made again whenever that
     * script runs (the actor loaded, moved or edited), and a slot set on it is not kept for certain.
     * @param Component  The component; none gives "".
     * @return "instance", "native", "blueprint" or "construction script"; "" for none.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static FString ComponentCreationMethod(UActorComponent* Component);

    /**
     * Whether a world is partitioned (world partition): such a world opens in the editor with few of its actors
     * loaded, and the scene tool loads every one before it walks them. Editor Python cannot ask it.
     * @param World  The world; none gives false.
     * @return True for a partitioned world.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static bool IsPartitionedWorld(UWorld* World);

    /**
     * Route a thin-glass material's transmittance through the thermal side's Flag (see
     * RS::Thermal::Branch::ThinTranslucentBypassesSwitch): its Thin Translucent Material Output (added when it has
     * none) takes its TransmittanceColor from Lerp(own, 0, Flag) and its SurfaceCoverage from Lerp(own, 1, Flag), an
     * unwired input's own value its default (0.5 grey, coverage 1). Each node added carries Desc. Idempotent: a routed
     * input is left as it is. Recompile and save the material after.
     * @param Material  The base material; it must carry an MF_ThermalSide call (edit it first).
     * @param Desc      The description each node added carries (how the scene tool knows its own nodes).
     * @return Empty when routed; else why not (nothing is changed then).
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static FString WireThinTranslucentThroughSwitch(UMaterial* Material, const FString& Desc);

    /**
     * Whether a material's thin-glass transmittance passes the switch (RS::Thermal::Branch::ThinTranslucentBypassesSwitch).
     * @param Material  The base material; none gives true.
     * @return True when the thermal view would see through it.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static bool ThinTranslucentBypassesSwitch(UMaterial* Material);

    /**
     * Wire a material's own BaseColor into its MF_ThermalSide call's OwnBaseColor input: the very output that feeds its
     * MF_SensorSwitch call's OwnBaseColor. Idempotent: a wired input is left as it is. Recompile and save the material
     * after.
     * @param Material  The base material; it must carry both calls, the switch's OwnBaseColor wired (edit it first).
     * @param OutWired  True when the wire was made now.
     * @return Empty when it is wired; else why not (nothing is changed then).
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static FString WireOwnColourToSide(UMaterial* Material, bool& OutWired);

    /**
     * WireOwnColourToSide for the material's own Roughness: the output that feeds its MF_SensorSwitch call's OwnRoughness
     * goes into its MF_ThermalSide call's OwnRoughness input (RS ADR-0060).
     * @param Material  The base material; it must carry both calls, the switch's OwnRoughness wired (edit it first).
     * @param OutWired  True when the wire was made now.
     * @return Empty when it is wired; else why not (nothing is changed then).
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static FString WireOwnRoughnessToSide(UMaterial* Material, bool& OutWired);

    /**
     * The mean linear luminance (Rec. 709 weights) of a material's or an instance's own BaseColor over the surfaces it is
     * on, drawn by the engine's material baking: some 16,000 points spread by area over the slots given (static meshes with
     * their instances, skeletal ones in their reference pose, at their real size and turn), each with its own texture
     * coordinates, normal, tangent, vertex colour and place; of a masked material, over the points its cut-out leaves (at
     * its own clip value). An instance's random number and the custom data of the instances and objects given are averaged over
     * as they are. What is not known is tried (the side a camera looks from: face on to 60 degrees; its distance: 1 to 100 m; custom
     * data that none of the surfaces has, which a running game may give: 0 to 1; the place on the screen: the halves of the
     * picture against each other), and a mean that moves by more than 0.05 over that is NOT measurable. Nor is a colour or a
     * cut-out that reads what no drawing of ours has (a landscape layer, a virtual texture, the scene's own pictures), or a
     * surface too far out for the drawing's floats (20 km). With no surface given: over one tile of
     * the texture coordinates on a flat square, where nothing of the surface can be read at all.
     * @param Material    A material the scene tool has edited, or an instance of one.
     * @param Components  The components that draw it, one for each slot.
     * @param Slots       The slot of each.
     * @param OutMean     The mean, 0..1; -1 unless Measured.
     * @param OutAssumed  When Measured: what the mean was averaged over and what was tried, each with how far the mean moved; empty
     *                    when all was known.
     * @param OutWhy      Empty when Measured; else why not.
     * @return Measured; NotMeasurable, which is true of the material itself; or Failed: the measuring did not work here
     *         (an editor that draws nothing, the baking module not there), which says nothing about the material.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static ERsColourMeasure MeanOwnColour(UMaterialInterface* Material, const TArray<UMeshComponent*>& Components,
                                          const TArray<int32>& Slots, float& OutMean, FString& OutAssumed, FString& OutWhy);

    /**
     * The material slots some section of a mesh component draws (RS::Thermal::Branch::DrawnSlots): what the scene
     * tool judges and edits, as the sensor judges them.
     * @param Mesh  The component; none gives none.
     * @return The slots, ascending; every slot when it cannot tell.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal Scene Tool")
    static TArray<int32> DrawnSlots(UMeshComponent* Mesh);
#endif
};
