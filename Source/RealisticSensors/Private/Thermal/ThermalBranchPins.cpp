// ThermalBranchPins.cpp — see Thermal/ThermalBranchPins.h.
#include "Thermal/ThermalBranchPins.h"

#include "Materials/Material.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionBreakMaterialAttributes.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionSetMaterialAttributes.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialParameterCollection.h"
#include "UObject/Package.h"   // GetTransientPackage
#include "UObject/UObjectIterator.h"
#include "Core/LogCategories.h"
#include "Engine/Engine.h"   // the worlds that run
#include "MaterialShared.h"   // FMaterialResource: CompileErrorsWhenCompiled
#include "Materials/MaterialAttributeDefinitionMap.h"   // a Set node's attribute by its id
#include "RHIShaderPlatform.h"   // GMaxRHIShaderPlatform
#include "LandscapeProxy.h"   // OutdatedGrassMaps
#include "Components/ActorComponent.h"   // ComponentCreationMethod
#include "Engine/World.h"   // IsPartitionedWorld
#include "Components/StaticMeshComponent.h"   // DrawnSlots
#include "Components/SkinnedMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshResources.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/SkinnedAssetCommon.h"   // FSkeletalMeshLODInfo
#include "Rendering/SkeletalMeshRenderData.h"
#include "Materials/MaterialExpressionThinTranslucentMaterialOutput.h"   // thin glass
#include "Materials/MaterialExpressionLinearInterpolate.h"

#if WITH_EDITORONLY_DATA
namespace
{
    /** An input's name, as the graph shows it (a function call's without its type: GetInputName adds " (V3)"). */
    FString NameOfInput(UMaterialExpression& Expression, const int32 Index)
    {
        if (const UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(&Expression))
        {
            return Call->GetInputNameWithType(Index, false).ToString();
        }
        return Expression.GetInputName(Index).ToString();
    }

    /** An expression's input of that name, or null. */
    FExpressionInput* InputNamed(UMaterialExpression& Expression, const FString& Name)
    {
        for (int32 i = 0; FExpressionInput* Input = Expression.GetInput(i); ++i)
        {
            if (NameOfInput(Expression, i) == Name) { return Input; }
        }
        return nullptr;
    }
}
#endif

namespace RS::Thermal::Branch
{
#if WITH_EDITORONLY_DATA
    namespace
    {
        /** Call Visit with the editor-only input of one switched pin (an FColorMaterialInput or FScalarMaterialInput).
         *  @return false for a pin that is not a switched pin. */
        template <class FData, class FVisit>
        bool VisitSwitchedPin(FData& Data, EMaterialProperty Pin, FVisit&& Visit)
        {
            switch (Pin)
            {
            case MP_BaseColor:     Visit(Data.BaseColor);     return true;
            case MP_Metallic:      Visit(Data.Metallic);      return true;
            case MP_Specular:      Visit(Data.Specular);      return true;
            case MP_Roughness:     Visit(Data.Roughness);     return true;
            case MP_EmissiveColor: Visit(Data.EmissiveColor); return true;
            case MP_Opacity:       Visit(Data.Opacity);       return true;
            default:               return false;
            }
        }
    }

    TConstArrayView<EMaterialProperty> SwitchedPins()
    {
        static const EMaterialProperty Pins[] = { MP_BaseColor, MP_Metallic, MP_Specular, MP_Roughness, MP_EmissiveColor,
                                                  MP_Opacity };
        return MakeArrayView(Pins);
    }

    TArray<EMaterialProperty> SwitchedPinsDrawingTheirConstant(const UMaterial& Material)
    {
        TArray<EMaterialProperty> Out;
        const UMaterialEditorOnlyData* Data = Material.GetEditorOnlyData();
        if (!Data || Material.bUseMaterialAttributes) { return Out; }
        for (const EMaterialProperty Pin : SwitchedPins())
        {
            VisitSwitchedPin(*Data, Pin, [&Out, Pin](const auto& Input)
            {
                if (Input.Expression && Input.UseConstant) { Out.Add(Pin); }
            });
        }
        return Out;
    }

    TArray<EMaterialProperty> ClearConstantOnSwitchedPins(UMaterial& Material)
    {
        TArray<EMaterialProperty> Out;
        UMaterialEditorOnlyData* Data = Material.GetEditorOnlyData();
        if (!Data || Material.bUseMaterialAttributes) { return Out; }
        for (const EMaterialProperty Pin : SwitchedPins())
        {
            VisitSwitchedPin(*Data, Pin, [&Out, Pin](auto& Input)
            {
                if (Input.Expression && Input.UseConstant)
                {
                    Input.UseConstant = 0;
                    Out.Add(Pin);
                }
            });
        }
        return Out;
    }

    bool TypedPinValue(const UMaterial& Material, const EMaterialProperty Pin, FLinearColor& OutValue)
    {
        const UMaterialEditorOnlyData* Data = Material.GetEditorOnlyData();
        if (!Data || Material.bUseMaterialAttributes) { return false; }
        const FVector4f Default = FMaterialAttributeDefinitionMap::GetDefaultValue(Pin);
        bool bTyped = false;
        VisitSwitchedPin(*Data, Pin, [&](const auto& Input)
        {
            if (!Input.Expression && !Input.UseConstant) { return; }
            FLinearColor Value;
            if constexpr (std::is_same_v<std::decay_t<decltype(Input.Constant)>, float>)
            {
                Value = FLinearColor(Input.Constant, 0.0f, 0.0f, 0.0f);
                bTyped = Value.R != Default.X;
            }
            else
            {
                Value = FLinearColor(Input.Constant);
                bTyped = Value.R != Default.X || Value.G != Default.Y || Value.B != Default.Z;
            }
            if (bTyped) { OutValue = Value; }
        });
        return bTyped;
    }

    bool IsSwitchCall(const UMaterialExpression* Expression)
    {
        const UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(Expression);
        // The plugin's switch, named by its asset (Content/Python/thermal_scene_build.py, P_SWITCH).
        static const FString SwitchPath = TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_SensorSwitch.MF_SensorSwitch");
        return Call && Call->MaterialFunction && Call->MaterialFunction->GetPathName() == SwitchPath;
    }

    namespace
    {
        /** A Set Material Attributes node's input for one attribute, or null when it does not set it. */
        const FExpressionInput* SetInput(const UMaterialExpressionSetMaterialAttributes& Set, const EMaterialProperty Pin)
        {
            const int32 Index = Set.AttributeSetTypes.IndexOfByKey(FMaterialAttributeDefinitionMap::GetID(Pin));
            return Index == INDEX_NONE || !Set.Inputs.IsValidIndex(Index + 1) ? nullptr : &Set.Inputs[Index + 1];
        }

        /** A Make Material Attributes node's input for one switched pin. */
        const FExpressionInput* MakeInput(const UMaterialExpressionMakeMaterialAttributes& Make, const EMaterialProperty Pin)
        {
            switch (Pin)
            {
            case MP_BaseColor:     return &Make.BaseColor;
            case MP_Metallic:      return &Make.Metallic;
            case MP_Specular:      return &Make.Specular;
            case MP_Roughness:     return &Make.Roughness;
            case MP_EmissiveColor: return &Make.EmissiveColor;
            case MP_Opacity:       return &Make.Opacity;
            default:               return nullptr;
            }
        }
    }

    bool OpacityBypassesSwitch(const UMaterial& Material)
    {
        const UMaterialEditorOnlyData* Data = Material.GetEditorOnlyData();
        if (!Data) { return false; }
        const FExpressionInput* Opacity = &Data->Opacity;
        if (Material.bUseMaterialAttributes)
        {
            const UMaterialExpression* Root = Data->MaterialAttributes.Expression;
            if (!Root) { return false; }
            if (const UMaterialExpressionMakeMaterialAttributes* Make = Cast<UMaterialExpressionMakeMaterialAttributes>(Root))
            {
                Opacity = &Make->Opacity;
            }
            else if (const UMaterialExpressionSetMaterialAttributes* Set = Cast<UMaterialExpressionSetMaterialAttributes>(Root))
            {
                Opacity = SetInput(*Set, MP_Opacity);
                // Not set there: the attributes its first input passes on carry an Opacity of their own.
                if (!Opacity) { return Set->Inputs.Num() > 0 && Set->Inputs[0].Expression != nullptr; }
            }
            else
            {
                return true;   // a function call, a blend: its Opacity is its own
            }
        }
        if (!Opacity->Expression) { return false; }
        return !IsSwitchCall(Opacity->Expression);
    }

    TArray<EMaterialProperty> SwitchedPinsNotFedBySwitch(const UMaterial& Material)
    {
        TArray<EMaterialProperty> Out;
        const UMaterialEditorOnlyData* Data = Material.GetEditorOnlyData();
        const UMaterialExpression* Root = Data ? Data->MaterialAttributes.Expression : nullptr;
        const UMaterialExpressionMakeMaterialAttributes* Make = Cast<UMaterialExpressionMakeMaterialAttributes>(Root);
        const UMaterialExpressionSetMaterialAttributes* Set = Cast<UMaterialExpressionSetMaterialAttributes>(Root);
        for (const EMaterialProperty Pin : SwitchedPins())
        {
            const FExpressionInput* In = nullptr;
            if (!Data)
            {
            }
            else if (!Material.bUseMaterialAttributes)
            {
                VisitSwitchedPin(*Data, Pin, [&In](const FExpressionInput& Input) { In = &Input; });
            }
            else if (Make)
            {
                In = MakeInput(*Make, Pin);
            }
            else if (Set && Set->Inputs.Num() > 0 && Set->Inputs[0].Expression)
            {
                In = SetInput(*Set, Pin);
            }
            if (!In || !IsSwitchCall(In->Expression)) { Out.Add(Pin); continue; }
            // The switch's output of this pin's name, not another one (BaseColor wired from its Emissive draws the
            // wrong value in every view): MF_SensorSwitch names its outputs as the pins, Emissive for EmissiveColor.
            const FString Want = Pin == MP_EmissiveColor ? FString(TEXT("Emissive")) : PinName(Pin);
            const TArray<FExpressionOutput>& Outputs = In->Expression->Outputs;
            if (!Outputs.IsValidIndex(In->OutputIndex) || Outputs[In->OutputIndex].OutputName.ToString() != Want)
            {
                Out.Add(Pin);
            }
        }
        return Out;
    }

    FString DirectCollectionRead(const UMaterial& Material, const UMaterialParameterCollection* Collection)
    {
        if (!Collection) { return FString(); }
        // The plugin's scene function, named by its asset (Content/Python/thermal_scene_build.py, P_SCENE).
        static const FString ScenePath = TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_ThermalScene.MF_ThermalScene");
        TSet<const UMaterialFunctionInterface*> Seen;
        TFunction<FString(TConstArrayView<TObjectPtr<UMaterialExpression>>)> Walk =
            [&](TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions) -> FString
        {
            for (const UMaterialExpression* E : Expressions)
            {
                if (const UMaterialExpressionCollectionParameter* Read = Cast<UMaterialExpressionCollectionParameter>(E))
                {
                    if (Read->Collection == Collection) { return Read->ParameterName.ToString(); }
                    continue;
                }
                const UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(E);
                const UMaterialFunctionInterface* Fn = Call ? Call->MaterialFunction.Get() : nullptr;
                if (!Fn || Seen.Contains(Fn) || Fn->GetPathName() == ScenePath) { continue; }
                Seen.Add(Fn);
                const FString Found = Walk(Fn->GetExpressions());
                if (!Found.IsEmpty()) { return Found; }
            }
            return FString();
        };
        return Walk(Material.GetExpressions());
    }

    FString PinName(EMaterialProperty Pin)
    {
        switch (Pin)
        {
        case MP_BaseColor:     return TEXT("BaseColor");
        case MP_Metallic:      return TEXT("Metallic");
        case MP_Specular:      return TEXT("Specular");
        case MP_Roughness:     return TEXT("Roughness");
        case MP_EmissiveColor: return TEXT("EmissiveColor");
        case MP_Opacity:       return TEXT("Opacity");
        default:               return FString::Printf(TEXT("pin %d"), static_cast<int32>(Pin));
        }
    }
#endif
}

#if WITH_EDITOR
namespace
{
    TArray<FString> Names(const TArray<EMaterialProperty>& Pins)
    {
        TArray<FString> Out;
        for (const EMaterialProperty Pin : Pins) { Out.Add(RS::Thermal::Branch::PinName(Pin)); }
        return Out;
    }
}

TArray<FString> URsThermalBranchPinLibrary::SwitchedPinsDrawingTheirConstant(UMaterial* Material)
{
    return Material ? Names(RS::Thermal::Branch::SwitchedPinsDrawingTheirConstant(*Material)) : TArray<FString>();
}

TArray<FString> URsThermalBranchPinLibrary::ClearConstantOnSwitchedPins(UMaterial* Material)
{
    if (!Material) { return {}; }
    Material->Modify();
    return Names(RS::Thermal::Branch::ClearConstantOnSwitchedPins(*Material));
}

bool URsThermalBranchPinLibrary::TypedPinValue(UMaterial* Material, const EMaterialProperty Pin, FLinearColor& OutValue)
{
    OutValue = FLinearColor::Black;
    return Material && RS::Thermal::Branch::TypedPinValue(*Material, Pin, OutValue);
}

TArray<FString> URsThermalBranchPinLibrary::CompileErrorsWhenCompiled(UMaterialInterface* Material)
{
    if (!Material) { return { TEXT("no material") }; }
    FMaterialResource* Resource = Material->GetMaterialResource(GMaxRHIShaderPlatform);
    if (!Resource) { return { TEXT("no material resource for this shader platform") }; }
    // As UMaterialEditingLibrary::GetStatistics waits for a material's shaders.
    if (!Resource->IsGameThreadShaderMapComplete())
    {
        Resource->SubmitCompileJobs_GameThread(EShaderCompileJobPriority::High);
    }
    Resource->FinishCompilation();
    TArray<FString> Errors = Resource->GetCompileErrors();
    if (Errors.Num() == 0 && !Resource->GetGameThreadShaderMap())
    {
        Errors.Add(TEXT("no shader map after compiling"));
    }
    return Errors;
}

int32 URsThermalBranchPinLibrary::NumTexturesBound(UMaterialInterface* Material)
{
    const FMaterialResource* const Resource = Material ? Material->GetMaterialResource(GMaxRHIShaderPlatform) : nullptr;
    const FMaterialShaderMap* const Map = Resource ? Resource->GetGameThreadShaderMap() : nullptr;
    int32 Num = 0;
    for (int32 Type = 0; Map && Type < static_cast<int32>(EMaterialTextureParameterType::Count); ++Type)
    {
        const EMaterialTextureParameterType Kind = static_cast<EMaterialTextureParameterType>(Type);
        const int32 Each = Kind == EMaterialTextureParameterType::Virtual ? 2 : 1;   // its tiles, and the table that finds them
        Num += Each * Map->GetUniformExpressionSet().GetNumTextures(Kind);
    }
    return Num;
}

bool URsThermalBranchPinLibrary::SetOpacityMaskClipOverride(UMaterialInstanceConstant* Instance, const float Value)
{
    if (!Instance) { return false; }
    FMaterialInstanceBasePropertyOverrides Overrides = Instance->BasePropertyOverrides;
    if (Overrides.bOverride_OpacityMaskClipValue && Overrides.OpacityMaskClipValue == Value) { return false; }
    Overrides.bOverride_OpacityMaskClipValue = true;
    Overrides.OpacityMaskClipValue = Value;
    Instance->Modify();
    Instance->UpdateStaticPermutation(Instance->GetStaticParameters(), Overrides);
    return true;
}

namespace
{
    /** An expression's output of that name, by index; INDEX_NONE when it has none. */
    int32 OutputNamed(UMaterialExpression& Expression, const FString& Name)
    {
        const TArray<FExpressionOutput>& Outputs = Expression.GetOutputs();
        for (int32 i = 0; i < Outputs.Num(); ++i)
        {
            if (Outputs[i].OutputName.ToString() == Name) { return i; }
        }
        return INDEX_NONE;
    }

    FString OutputNames(UMaterialExpression& Expression)
    {
        TArray<FString> Out;
        for (const FExpressionOutput& O : Expression.GetOutputs()) { Out.Add(O.OutputName.ToString()); }
        return FString::Join(Out, TEXT(", "));
    }

    FString InputNames(UMaterialExpression& Expression)
    {
        TArray<FString> Out;
        for (int32 i = 0; Expression.GetInput(i); ++i) { Out.Add(NameOfInput(Expression, i)); }
        return FString::Join(Out, TEXT(", "));
    }
}

FString URsThermalBranchPinLibrary::WireSwitchAroundAttributes(UMaterial* Material, UMaterialExpression* BreakNode,
                                                               UMaterialExpression* Switch, UMaterialExpression* SetNode)
{
    UMaterialExpressionBreakMaterialAttributes* Break = Cast<UMaterialExpressionBreakMaterialAttributes>(BreakNode);
    UMaterialExpressionSetMaterialAttributes* Set = Cast<UMaterialExpressionSetMaterialAttributes>(SetNode);
    if (!Material || !Break || !Set || !RS::Thermal::Branch::IsSwitchCall(Switch))
    {
        return TEXT("wants the material, a Break and a Set Material Attributes node, and an MF_SensorSwitch call");
    }
    UMaterialEditorOnlyData* Data = Material->GetEditorOnlyData();
    if (!Data || !Material->bUseMaterialAttributes) { return TEXT("the material does not use material attributes"); }
    UMaterialExpression* const Source = Data->MaterialAttributes.Expression;
    const int32 SourceOut = Data->MaterialAttributes.OutputIndex;
    if (!Source) { return TEXT("nothing is wired to its material attributes"); }
    if (Source == Set || Source == Switch || Source == Break) { return TEXT("its attributes pin is fed by the nodes given"); }
    Material->Modify();
    Break->MaterialAttributes.Connect(SourceOut, Source);
    if (!Set->ConnectInputAttribute(MP_MaterialAttributes, Source, SourceOut))
    {
        return TEXT("could not wire its attributes into the Set node");
    }
    for (const EMaterialProperty Pin : RS::Thermal::Branch::SwitchedPins())
    {
        const FString Attribute = RS::Thermal::Branch::PinName(Pin);   // the Break node's output names
        const FString OnSwitch = Pin == MP_EmissiveColor ? FString(TEXT("Emissive")) : Attribute;   // MF_SensorSwitch's
        const int32 BreakOut = OutputNamed(*Break, Attribute);
        const int32 SwitchOut = OutputNamed(*Switch, OnSwitch);
        FExpressionInput* const Own = InputNamed(*Switch, TEXT("Own") + OnSwitch);
        if (BreakOut == INDEX_NONE || SwitchOut == INDEX_NONE || !Own)
        {
            return FString::Printf(TEXT("%s: the Break node's output %s, the switch's output %s, its input Own%s: %s, %s, %s ")
                                   TEXT("(the switch's inputs: %s; outputs: %s)"), *Attribute, *Attribute, *OnSwitch, *OnSwitch,
                                   BreakOut == INDEX_NONE ? TEXT("missing") : TEXT("found"),
                                   SwitchOut == INDEX_NONE ? TEXT("missing") : TEXT("found"), Own ? TEXT("found") : TEXT("missing"),
                                   *InputNames(*Switch), *OutputNames(*Switch));
        }
        Own->Connect(BreakOut, Break);
        if (!Set->ConnectInputAttribute(Pin, Switch, SwitchOut))
        {
            return FString::Printf(TEXT("could not wire the switch's %s into the Set node"), *OnSwitch);
        }
    }
    Data->MaterialAttributes.Connect(0, Set);
    return FString();
}

TArray<FString> URsThermalBranchPinLibrary::SwitchedPinsNotFedBySwitch(UMaterial* Material)
{
    if (!Material) { return Names(TArray<EMaterialProperty>(RS::Thermal::Branch::SwitchedPins())); }
    return Names(RS::Thermal::Branch::SwitchedPinsNotFedBySwitch(*Material));
}

int32 URsThermalBranchPinLibrary::OutdatedGrassMaps(ALandscapeProxy* Landscape)
{
    return Landscape && Landscape->GetWorld() ? Landscape->GetOutdatedGrassMapCount() : 0;
}

FString URsThermalBranchPinLibrary::ComponentCreationMethod(UActorComponent* Component)
{
    if (!Component) { return FString(); }
    switch (Component->CreationMethod)
    {
    case EComponentCreationMethod::Native:                  return TEXT("native");
    case EComponentCreationMethod::SimpleConstructionScript: return TEXT("blueprint");
    case EComponentCreationMethod::UserConstructionScript:  return TEXT("construction script");
    case EComponentCreationMethod::Instance:                return TEXT("instance");
    }
    return FString();
}

bool URsThermalBranchPinLibrary::IsPartitionedWorld(UWorld* World)
{
    return World && World->IsPartitionedWorld();
}

namespace
{
    /** Whether a game runs, by itself or in the editor; then a Warning that names the tool's call, which the engine would stop at. */
    bool RefusedInGame(const TCHAR* Call)
    {
        bool bGame = !GIsEditor && !IsRunningCommandlet();
        if (GEngine)
        {
            for (const FWorldContext& Context : GEngine->GetWorldContexts()) { bGame |= Context.WorldType == EWorldType::Game || Context.WorldType == EWorldType::PIE; }
        }
        if (bGame) { UE_LOG(LogRealisticSensors, Warning, TEXT("%s is for the scene tool in the editor: it does nothing while a game runs."), Call); }
        return bGame;
    }
}

void URsThermalBranchPinLibrary::SetInstanceScalar(UMaterialInstanceConstant* Instance, const FName Name, const float Value)
{
    if (!Instance || RefusedInGame(TEXT("SetInstanceScalar"))) { return; }
    Instance->Modify();
    Instance->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(Name), Value);
    // Its children draw with what they worked out from it before, until told: the engine's own editing of an instance does the
    // same for them (RecacheMaterialInstanceUniformExpressions, which no module can call).
    for (TObjectIterator<UMaterialInstance> It(RF_ClassDefaultObject, /*bIncludeDerivedClasses*/ true, EInternalObjectFlags::Garbage); It; ++It)
    {
        if (*It != Instance && It->IsChildOf(Instance)) { It->RecacheUniformExpressions(/*bRecreateUniformBuffer*/ false); }
    }
}

void URsThermalBranchPinLibrary::CollectGarbageNow()
{
    if (RefusedInGame(TEXT("CollectGarbageNow"))) { return; }
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
}

bool URsThermalBranchPinLibrary::DeleteExpressionInFunction(UMaterialFunction* Function, UMaterialExpression* Expression)
{
    if (!Function || !Expression || !Function->GetExpressions().Contains(Expression)) { return false; }
    Function->Modify();
    Function->GetExpressionCollection().RemoveExpression(Expression);
    // NOTE: out of the package, so the save cannot keep it; garbage only where the engine allows it.
    Expression->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
    if (!Expression->IsRooted()) { Expression->MarkAsGarbage(); }
    return true;
}
#endif

namespace RS::Thermal::Branch
{
    bool DrawnSlots(const UMeshComponent& Mesh, TBitArray<>& OutDrawn)
    {
        const int32 NumSlots = Mesh.GetNumMaterials();
        OutDrawn.Init(false, NumSlots);
        auto All = [&OutDrawn, NumSlots]()
        {
            OutDrawn.Init(true, NumSlots);
            return false;
        };
        auto Mark = [&OutDrawn, NumSlots](const int32 Slot) { if (Slot >= 0 && Slot < NumSlots) { OutDrawn[Slot] = true; } };
        int32 Sections = 0;
        if (const UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(&Mesh))
        {
            const UStaticMesh* Asset = Static->GetStaticMesh();
            const FStaticMeshRenderData* Data = Asset ? Asset->GetRenderData() : nullptr;
            if (!Data || Asset->IsCompiling()) { return All(); }
            // Every level of detail (a Nanite mesh draws the sections of the first one: Nanite::FSceneProxy).
            for (const FStaticMeshLODResources& LOD : Data->LODResources)
            {
                for (const FStaticMeshSection& Section : LOD.Sections)
                {
                    Mark(Section.MaterialIndex);
                    ++Sections;
                }
            }
        }
        else if (const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(&Mesh))
        {
            const USkinnedAsset* Asset = Skinned->GetSkinnedAsset();
            const FSkeletalMeshRenderData* Data = Asset ? Asset->GetResourceForRendering() : nullptr;
            if (!Data || Asset->IsCompiling()) { return All(); }
            for (int32 Level = 0; Level < Data->LODRenderData.Num(); ++Level)
            {
                // A level's material map, where it has one, names each section's slot (USkinnedMeshComponent's own
                // reading of it: FSkeletalMeshSceneProxy).
                const FSkeletalMeshLODInfo* Info = Asset->GetLODInfo(Level);
                const TArray<FSkelMeshRenderSection>& RenderSections = Data->LODRenderData[Level].RenderSections;
                for (int32 Index = 0; Index < RenderSections.Num(); ++Index)
                {
                    int32 Slot = RenderSections[Index].MaterialIndex;
                    if (Info && Info->LODMaterialMap.IsValidIndex(Index) && Info->LODMaterialMap[Index] != INDEX_NONE)
                    {
                        Slot = Info->LODMaterialMap[Index];
                    }
                    Mark(Slot);
                    ++Sections;
                }
            }
        }
        else
        {
            return All();   // a kind whose sections this does not read
        }
        return Sections > 0 ? true : All();
    }

#if WITH_EDITORONLY_DATA
    bool IsSideCall(const UMaterialExpression* Expression)
    {
        const UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(Expression);
        // The plugin's thermal side (Content/Python/thermal_scene_build.py, P_SIDE).
        static const FString SidePath = TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_ThermalSide.MF_ThermalSide");
        return Call && Call->MaterialFunction && Call->MaterialFunction->GetPathName() == SidePath;
    }

    namespace
    {
        /** Whether a material's MF_ThermalSide call has this input wired. */
        bool SideTakes(const UMaterial& Material, const TCHAR* InputName)
        {
            for (UMaterialExpression* E : Material.GetExpressions())
            {
                if (!IsSideCall(E)) { continue; }
                const FExpressionInput* const Own = InputNamed(*E, InputName);
                return Own && Own->Expression;
            }
            return false;
        }
    }

    const FExpressionInput* SwitchInputOf(const UMaterial& Material, const TCHAR* InputName)
    {
        for (UMaterialExpression* E : Material.GetExpressions())
        {
            if (!IsSwitchCall(E)) { continue; }
            const FExpressionInput* const Own = InputNamed(*E, InputName);
            return Own && Own->Expression ? Own : nullptr;
        }
        return nullptr;
    }

    bool SideTakesOwnColour(const UMaterial& Material) { return SideTakes(Material, TEXT("OwnBaseColor")); }

    bool SideTakesOwnRoughness(const UMaterial& Material) { return SideTakes(Material, TEXT("OwnRoughness")); }

    namespace
    {
        /** The thin glass output of a material's graph, or null. */
        UMaterialExpressionThinTranslucentMaterialOutput* ThinOutputOf(const UMaterial& Material)
        {
            for (UMaterialExpression* E : Material.GetExpressions())
            {
                if (UMaterialExpressionThinTranslucentMaterialOutput* Thin = Cast<UMaterialExpressionThinTranslucentMaterialOutput>(E))
                {
                    return Thin;
                }
            }
            return nullptr;
        }

        /** Whether an input is Lerp(own, Target, Flag of MF_ThermalSide), its B unwired at Target. */
        bool IsRoutedInput(const FExpressionInput& In, const float Target)
        {
            const UMaterialExpressionLinearInterpolate* Lerp = Cast<UMaterialExpressionLinearInterpolate>(In.Expression);
            if (!Lerp || Lerp->B.Expression || Lerp->ConstB != Target || !IsSideCall(Lerp->Alpha.Expression)) { return false; }
            const UMaterialExpression* Side = Lerp->Alpha.Expression;
            return Side->Outputs.IsValidIndex(Lerp->Alpha.OutputIndex)
                && Side->Outputs[Lerp->Alpha.OutputIndex].OutputName == FName(TEXT("Flag"));
        }
    }

    bool ThinTranslucentBypassesSwitch(const UMaterial& Material)
    {
        const UMaterialEditorOnlyData* Data = Material.GetEditorOnlyData();
        if (!Data || Data->FrontMaterial.IsConnected()) { return true; }
        const UMaterialExpressionThinTranslucentMaterialOutput* Thin = ThinOutputOf(Material);
        return !Thin || !IsRoutedInput(Thin->TransmittanceColor, 0.0f) || !IsRoutedInput(Thin->SurfaceCoverage, 1.0f);
    }
#endif
}

#if WITH_EDITOR
FString URsThermalBranchPinLibrary::WireThinTranslucentThroughSwitch(UMaterial* Material, const FString& Desc)
{
    using namespace RS::Thermal::Branch;
    if (!Material) { return TEXT("no material"); }
    UMaterialEditorOnlyData* Data = Material->GetEditorOnlyData();
    if (!Data) { return TEXT("no editor graph"); }
    if (Data->FrontMaterial.IsConnected())
    {
        return TEXT("a Substrate material (its front material is wired): its transmittance is its own graph's");
    }
    UMaterialExpression* Side = nullptr;
    for (UMaterialExpression* E : Material->GetExpressions())
    {
        if (IsSideCall(E)) { Side = E; break; }
    }
    if (!Side) { return TEXT("no MF_ThermalSide call (edit the material first)"); }
    int32 FlagOut = INDEX_NONE;
    for (int32 i = 0; i < Side->Outputs.Num(); ++i)
    {
        if (Side->Outputs[i].OutputName == FName(TEXT("Flag"))) { FlagOut = i; }
    }
    if (FlagOut == INDEX_NONE) { return TEXT("its MF_ThermalSide call has no Flag output"); }
    Material->Modify();
    UMaterialExpressionThinTranslucentMaterialOutput* Thin = ThinOutputOf(*Material);
    if (!Thin)
    {
        Thin = NewObject<UMaterialExpressionThinTranslucentMaterialOutput>(Material);
        Thin->Desc = Desc;
        Thin->MaterialExpressionEditorX = Side->MaterialExpressionEditorX + 700;
        Thin->MaterialExpressionEditorY = Side->MaterialExpressionEditorY + 600;
        Material->GetExpressionCollection().AddExpression(Thin);
    }
    // Each input: Lerp(its own value, Target, Flag); an unwired input's own value is the engine's default for it
    // (UMaterialExpressionThinTranslucentMaterialOutput::Compile: 0.5 grey, coverage 1).
    auto Route = [Material, Side, FlagOut, Thin, &Desc](FExpressionInput& In, const float Own, const float Target, const int32 Row)
    {
        if (IsRoutedInput(In, Target)) { return; }
        UMaterialExpressionLinearInterpolate* Lerp = NewObject<UMaterialExpressionLinearInterpolate>(Material);
        Lerp->Desc = Desc;
        Lerp->MaterialExpressionEditorX = Thin->MaterialExpressionEditorX - 300;
        Lerp->MaterialExpressionEditorY = Thin->MaterialExpressionEditorY + 150 * Row;
        Material->GetExpressionCollection().AddExpression(Lerp);
        if (In.Expression) { Lerp->A = In; }
        else { Lerp->ConstA = Own; }
        Lerp->ConstB = Target;
        Lerp->Alpha.Connect(FlagOut, Side);
        In.Connect(0, Lerp);
    };
    Route(Thin->TransmittanceColor, 0.5f, 0.0f, 0);
    Route(Thin->SurfaceCoverage, 1.0f, 1.0f, 1);
    Material->UpdateCachedExpressionData();
    return RS::Thermal::Branch::ThinTranslucentBypassesSwitch(*Material) ? TEXT("routed, and still not read as routed") : FString();
}

namespace
{
    /** Wire what feeds one own input of a material's MF_SensorSwitch call into the MF_ThermalSide call's input of the same
     *  name (URsThermalBranchPinLibrary::WireOwnColourToSide). */
    FString WireSwitchInputToSide(UMaterial& Material, const TCHAR* InputName, bool& OutWired)
    {
        const FExpressionInput* const Own = RS::Thermal::Branch::SwitchInputOf(Material, InputName);
        if (!Own) { return FString::Printf(TEXT("no MF_SensorSwitch call with its %s wired (edit the material first)"), InputName); }
        for (UMaterialExpression* E : Material.GetExpressions())
        {
            if (!RS::Thermal::Branch::IsSideCall(E)) { continue; }
            FExpressionInput* const In = InputNamed(*E, InputName);
            if (!In)
            {
                return FString::Printf(TEXT("its MF_ThermalSide call has no %s input (build the thermal side's assets again)"),
                                       InputName);
            }
            if (In->Expression) { return FString(); }
            Material.Modify();
            In->Connect(Own->OutputIndex, Own->Expression);
            OutWired = true;
            return FString();
        }
        return TEXT("no MF_ThermalSide call (edit the material first)");
    }
}

FString URsThermalBranchPinLibrary::WireOwnColourToSide(UMaterial* Material, bool& OutWired)
{
    OutWired = false;
    if (!Material) { return TEXT("no material"); }
    if (RS::Thermal::Branch::SideTakesOwnColour(*Material)) { return FString(); }
    return WireSwitchInputToSide(*Material, TEXT("OwnBaseColor"), OutWired);
}

FString URsThermalBranchPinLibrary::WireOwnRoughnessToSide(UMaterial* Material, bool& OutWired)
{
    OutWired = false;
    if (!Material) { return TEXT("no material"); }
    if (RS::Thermal::Branch::SideTakesOwnRoughness(*Material)) { return FString(); }
    return WireSwitchInputToSide(*Material, TEXT("OwnRoughness"), OutWired);
}

bool URsThermalBranchPinLibrary::ThinTranslucentBypassesSwitch(UMaterial* Material)
{
    return !Material || RS::Thermal::Branch::ThinTranslucentBypassesSwitch(*Material);
}

TArray<int32> URsThermalBranchPinLibrary::DrawnSlots(UMeshComponent* Mesh)
{
    TArray<int32> Out;
    if (!Mesh) { return Out; }
    TBitArray<> Drawn;
    RS::Thermal::Branch::DrawnSlots(*Mesh, Drawn);
    for (TConstSetBitIterator<> It(Drawn); It; ++It) { Out.Add(It.GetIndex()); }
    return Out;
}
#endif
