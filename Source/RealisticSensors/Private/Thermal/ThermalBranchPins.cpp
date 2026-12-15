// ThermalBranchPins.cpp — see Thermal/ThermalBranchPins.h.
#include "Thermal/ThermalBranchPins.h"

#include "Materials/Material.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialParameterCollection.h"
#include "UObject/Package.h"   // GetTransientPackage
#include "MaterialShared.h"   // FMaterialResource: CompileErrorsWhenCompiled
#include "RHIShaderPlatform.h"   // GMaxRHIShaderPlatform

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

    bool OpacityBypassesSwitch(const UMaterial& Material)
    {
        const UMaterialEditorOnlyData* Data = Material.GetEditorOnlyData();
        if (!Data) { return false; }
        const FExpressionInput* Opacity = &Data->Opacity;
        if (Material.bUseMaterialAttributes)
        {
            const UMaterialExpressionMakeMaterialAttributes* Make =
                Cast<UMaterialExpressionMakeMaterialAttributes>(Data->MaterialAttributes.Expression);
            if (!Make) { return false; }
            Opacity = &Make->Opacity;
        }
        if (!Opacity->Expression) { return false; }
        const UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(Opacity->Expression);
        // The plugin's switch, named by its asset (Content/Python/thermal_branch_build.py, P_SWITCH).
        static const FString SwitchPath = TEXT("/RealisticSensors/Materials/MaterialFunctions/MF_SensorSwitch.MF_SensorSwitch");
        return !(Call && Call->MaterialFunction && Call->MaterialFunction->GetPathName() == SwitchPath);
    }

    FString DirectCollectionRead(const UMaterial& Material, const UMaterialParameterCollection* Collection)
    {
        if (!Collection) { return FString(); }
        // The plugin's scene function, named by its asset (Content/Python/thermal_branch_build.py, P_SCENE).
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

TArray<FString> URsThermalBranchPinLibrary::CompileErrorsWhenCompiled(UMaterial* Material)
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
